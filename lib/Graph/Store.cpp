#include "graphc/Graph/Store.h"
#include "Binding.h"
#include "Database.h"
#include "Pages.h"
#include "graphc/Graph/Expressions.h"
#include <algorithm>
#include <cctype>

namespace graphc {
using detail::Statement;

namespace {
bool usePages(const Snapshot &snapshot) {
  if (snapshot.size() >= detail::Pages::Capacity)
    return true;
  // A small number of large values can dominate reopen costs. Count the
  // actual logical bytes that dense reads must decode, including duplicates.
  size_t bytes = 0;
  for (const auto &[_, node] : snapshot.nodes()) {
    bytes += node->encodedBytes();
    if (bytes >= 1024 * 1024)
      return true;
  }
  return false;
}
} // namespace

Transaction::Transaction(Store &store, std::string branch, Snapshot snapshot)
    : store(store), branch(std::move(branch)), original(std::move(snapshot)) {}

Bindings &Transaction::write() {
  if (closed)
    throw Error("transaction", "transaction already committed");
  validated.reset();
  if (!staged)
    staged = original.pages ? std::make_shared<Bindings>()
                            : std::make_shared<Bindings>(original.nodes());
  else if (staged.use_count() > 1)
    staged = std::make_shared<Bindings>(*staged);
  return *staged;
}

const Node *Transaction::find(NodeID id) const {
  if (!staged)
    return original.find(id);
  auto it = staged->find(id);
  if (it != staged->end())
    return it->second.get();
  return original.pages ? original.find(id) : nullptr;
}

void Transaction::put(Node node) {
  // The graph store also accepts opaque payloads from low-level clients.
  // Only infer a correspondence between two executable function bodies.
  auto function = [](const Node &n) {
    return n.kind == NodeKind::Function && n.payload.find("body") &&
           n.payload.find("interface") && n.payload.find("effects");
  };
  if (node.expressionIDs.empty() && function(node))
    if (auto *old = find(node.id); old && function(*old)) {
      putExact(trackExpressions(*old, node));
      return;
    }
  putExact(node);
}

void Transaction::putExact(const Node &node) {
  if (const auto *old = original.find(node.id); old && old->kind != node.kind)
    throw Error("kind", "cannot change an existing node's kind", node.id.str());
  auto id = node.id;
  write()[id] = std::make_shared<Node>(node);
}
void Transaction::erase(NodeID id) {
  if (!find(id))
    throw Error("missing_node", "cannot erase missing node", id.str());
  if (original.pages)
    write()[id] = nullptr;
  else
    write().erase(id);
}

Transaction Transaction::fork() const {
  if (closed)
    throw Error("transaction", "transaction already committed");
  Transaction copy(store, branch, original);
  copy.staged = staged;
  copy.validated = validated;
  copy.mergeParents = mergeParents;
  return copy;
}

Snapshot Transaction::mergeBase(SnapshotID source) const {
  return store.commonAncestor(original.id(), source, mergeParents);
}

void Transaction::recordMerge(SnapshotID source) {
  if (closed)
    throw Error("transaction", "transaction already committed");
  if (source == original.id() ||
      std::ranges::find(mergeParents, source) != mergeParents.end())
    return;
  if (mergeParents.size() == 256)
    throw Error("limit", "at most 256 source commits per transaction");
  mergeParents.push_back(source);
}

Snapshot Transaction::preview() const {
  if (!validated) {
    if (!staged)
      validated = original;
    else if (original.pages)
      validated = Snapshot(0, original.pages->edit(*staged));
    else
      validated = Snapshot(0, staged);
    validated->number = 0;
    validated->draftBase = std::make_shared<Snapshot>(original);
  }
  return *validated;
}
Snapshot Transaction::commit() {
  if (closed)
    throw Error("transaction", "transaction already committed");
  auto snapshot = store.commit(*this);
  closed = true;
  return snapshot;
}

Store::Store(const std::string &filename)
    : db(std::make_shared<detail::Database>(filename)), mutex(db->mutex) {}
Store::Store(std::unique_ptr<detail::Database> reader)
    : db(std::move(reader)), mutex(db->mutex) {}
Store::~Store() = default;

std::unique_ptr<Store> Store::openReadOnlyPeer() const {
  std::lock_guard lock(mutex);
  auto *handle = db->get();
  auto *file = sqlite3_db_filename(handle, "main");
  if (!file || !*file)
    return {}; // In-memory databases have no independent file to reopen.
  auto checkPath = [&] {
    int moved = 0;
    int rc = sqlite3_file_control(handle, "main", SQLITE_FCNTL_HAS_MOVED, &moved);
    if (rc == SQLITE_NOTFOUND)
      return false;
    if (rc != SQLITE_OK || moved)
      throw Error("database", "cannot reopen a moved graph store");
    return true;
  };
  if (!checkPath())
    return {};
  // Materialize the WAL and shared-memory index on the writable handle.
  // A newly initialized database may not yet have performed a WAL read.
  db->execute("PRAGMA user_version");
  auto reader = std::make_unique<detail::Database>(file, detail::Database::Mode::CacheReader);
  if (!checkPath())
    return {};
  return std::unique_ptr<Store>(new Store(std::move(reader)));
}

bool Store::containsSnapshot(SnapshotID number) const {
  std::lock_guard lock(mutex);
  Statement query(*db, "SELECT 1 FROM snapshots WHERE id=?");
  return query.integer(1, number).step();
}

SnapshotID Store::root(std::string_view branch) const {
  Statement query(*db, "SELECT snapshot FROM roots WHERE name=?");
  if (!query.text(1, branch).step())
    throw Error("missing_branch", "unknown branch '" + std::string(branch) + "'");
  return query.number(0);
}

SnapshotID Store::headID(std::string_view branch) const {
  std::lock_guard lock(mutex);
  return root(branch);
}

Snapshot Store::head(std::string_view branch) const {
  // Old snapshots are immutable, so the two reads can safely be separate.
  return snapshot(headID(branch));
}

Snapshot Store::snapshot(SnapshotID number) const {
  std::lock_guard lock(mutex);
  // IDs distinguish metadata-only edits too. An external writer, even a raw
  // SQLite connection, makes us re-read the graph and check its hashes.
  int64_t version;
  {
    auto query = db->cached("PRAGMA data_version");
    if (!query->step())
      throw Error("database", "cannot read SQLite data version");
    version = query->number(0);
  }
  if (recent && recent->id() == number && version == recentVersion)
    return *recent;
  Statement header(*db, "SELECT digest FROM snapshots WHERE id=?");
  if (!header.integer(1, number).step())
    throw Error("missing_snapshot", "unknown snapshot " + std::to_string(number));
  if (auto pages = detail::Pages::read(db, number)) {
    if (pages->digest().hex() != header.string(0))
      throw Error("corrupt", "snapshot digest mismatch");
    recentVersion = version;
    recent = Snapshot(number, std::move(pages));
    return *recent;
  }
  auto bindings = std::make_shared<Bindings>();
  Statement query(*db, R"sql(
    SELECT b.node,b.revision,r.payload,b.metadata FROM bindings AS b
    JOIN revisions AS r ON b.revision=r.hash WHERE b.snapshot=? ORDER BY b.node
  )sql");
  query.integer(1, number);
  while (query.step()) {
    NodeID id = NodeID::parse(query.string(0));
    auto node =
        std::make_shared<Node>(Node::fromBytes(id, query.string(2), decode(query.string(3))));
    if (node->revision.hex() != query.string(1))
      throw Error("corrupt", "revision hash mismatch", id.str());
    bindings->emplace_hint(bindings->end(), id, std::move(node));
  }
  Snapshot result(number, std::move(bindings));
  if (result.digest().hex() != header.string(0))
    throw Error("corrupt", "snapshot digest mismatch");
  recentVersion = version;
  recent = result;
  return result;
}

Transaction Store::begin(std::string_view branch) {
  return Transaction(*this, std::string(branch), head(branch));
}

Transaction Store::scratch(Snapshot base) { return Transaction(*this, {}, std::move(base)); }

Snapshot Store::commit(const Transaction &tx) {
  if (tx.branch.empty())
    throw Error("transaction", "cannot commit a detached preview");
  Snapshot result = tx.preview();
  result.draftBase.reset();
  auto pages = result.pages;
  if (!pages && usePages(result))
    pages = detail::Pages::pack(db, result.nodes());
  std::lock_guard lock(mutex);
  detail::Write write(*db);
  auto base = tx.base().id();
  if (root(tx.branch) != base)
    throw Error("conflict", "branch advanced, retry against its new head");

  Statement(*db, "INSERT INTO snapshots(parent,digest) VALUES(?,?)")
      .integer(1, base)
      .text(2, result.digest().hex())
      .run();
  result.number = sqlite3_last_insert_rowid(db->get());
  if (!tx.mergeParents.empty()) {
    Statement parent(*db, "INSERT INTO merge_parents(snapshot,parent) VALUES(?,?)");
    for (auto source : tx.mergeParents)
      parent.integer(1, result.number).integer(2, source).run();
  }

  Statement revision(*db, "INSERT OR IGNORE INTO revisions(hash,payload) VALUES(?,?)");
  Statement edge(*db, "INSERT INTO edges(revision,target,kind) VALUES(?,?,?)");
  Statement binding(*db,
                    "INSERT INTO bindings(snapshot,node,revision,metadata) VALUES(?,?,?,?)");
  Statement origin(*db, "INSERT OR IGNORE INTO origins(revision,node) VALUES(?,?)");
  const Bindings empty;
  // Large snapshots store sparse edits. Seed the historical index once on
  // the first transition from a classic snapshot to a paged one.
  const auto &updates = tx.original.pages ? (tx.staged ? *tx.staged : empty) : result.nodes();
  for (const auto &[id, node] : updates) {
    if (!node)
      continue;
    auto key = node->revision.hex();
    if (tx.original.pages || tx.original.find(id) != node.get()) {
      revision.text(1, key).blob(2, node->canonical()).run();
      if (sqlite3_changes(db->get()))
        for (auto dep : node->dependencies)
          edge.text(1, key).text(2, dep.target.str()).text(3, name(dep.kind)).run();
    }
    if (pages)
      origin.text(1, key).text(2, id.str()).run();
    else
      binding.integer(1, result.id())
          .text(2, id.str())
          .text(3, key)
          .blob(4, encode(node->bindingData()))
          .run();
  }
  if (pages)
    pages->persist(result.id());
  Statement(*db, "UPDATE roots SET snapshot=? WHERE name=? AND snapshot=?")
      .integer(1, result.id())
      .text(2, tx.branch)
      .integer(3, base)
      .run();
  if (sqlite3_changes(db->get()) != 1)
    throw Error("conflict", "failed to advance branch");
  write.commit();
  return result;
}

void Store::branch(std::string_view name, SnapshotID from) {
  if (name.empty() || name.size() > 128 ||
      !std::all_of(name.begin(), name.end(), [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '/' || ch == '.';
      }))
    throw Error("branch", "invalid branch name");
  std::lock_guard lock(mutex);
  Statement(
      *db, "INSERT OR IGNORE INTO roots(name,snapshot) SELECT ?,id FROM snapshots WHERE id=?")
      .text(1, name)
      .integer(2, from)
      .run();
  if (sqlite3_changes(db->get()) != 1)
    throw Error("branch", "branch exists or source snapshot is missing");
}

std::vector<BranchHead> Store::branches() const {
  std::lock_guard lock(mutex);
  Statement query(*db, R"sql(
    SELECT roots.name,roots.snapshot,snapshots.digest
    FROM roots JOIN snapshots ON roots.snapshot=snapshots.id ORDER BY roots.name
  )sql");
  std::vector<BranchHead> result;
  while (query.step())
    result.push_back({query.string(0), query.number(1), Digest::parse(query.string(2))});
  return result;
}

std::vector<SnapshotID> Store::history(std::string_view branch) const {
  return history(headID(branch));
}

std::vector<SnapshotID> Store::history(SnapshotID head) const {
  std::lock_guard lock(mutex);
  Statement query(*db, R"sql(
    WITH RECURSIVE chain(id) AS (
      SELECT id FROM snapshots WHERE id=?
      UNION SELECT parent FROM snapshots JOIN chain USING(id) WHERE parent IS NOT NULL
    ) SELECT id FROM chain ORDER BY id DESC
  )sql");
  query.integer(1, head);
  std::vector<SnapshotID> result;
  while (query.step())
    result.push_back(query.number(0));
  if (result.empty())
    throw Error("missing_snapshot", "unknown snapshot " + std::to_string(head));
  return result;
}

std::optional<Snapshot> Store::predecessor(const Snapshot &view) const {
  if (!view.id())
    return view.draftBase ? std::optional(*view.draftBase) : std::nullopt;
  SnapshotID parent;
  {
    std::lock_guard lock(mutex);
    Statement query(*db, "SELECT parent FROM snapshots WHERE id=? AND digest=?");
    if (!query.integer(1, view.id()).text(2, view.digest().hex()).step())
      return {};
    parent = query.number(0);
  }
  return parent ? std::optional(snapshot(parent)) : std::nullopt;
}

std::vector<RevisionChange> Store::nodeHistory(SnapshotID head, NodeID id) const {
  std::lock_guard lock(mutex);
  if (!Statement(*db, "SELECT 1 FROM snapshots WHERE id=?").integer(1, head).step())
    throw Error("missing_snapshot", "unknown snapshot " + std::to_string(head));
  // Use one point lookup per ancestor. The selected page may be shared
  // across many consecutive snapshots, including unrelated changes.
  Statement query(*db, R"sql(
    WITH RECURSIVE chain(id,parent) AS (
      SELECT id,parent FROM snapshots WHERE id=?1
      UNION SELECT s.id,s.parent FROM snapshots s JOIN chain c ON s.id=c.parent
    )
    SELECT c.id,b.revision,b.metadata,
      (SELECT page FROM snapshot_pages WHERE snapshot=c.id AND first<=?2
       ORDER BY first DESC LIMIT 1)
    FROM chain c LEFT JOIN bindings b ON b.snapshot=c.id AND b.node=?2
    ORDER BY c.id
  )sql");
  query.integer(1, head).text(2, id.str());
  std::vector<RevisionChange> result;
  std::optional<detail::Pages::Note> old, current;
  std::optional<detail::BindingData> previous;
  std::string lastPage;
  while (query.step()) {
    auto revision = query.string(1), page = query.string(3);
    if (!page.empty()) {
      if (page != lastPage)
        current = detail::Pages::historical(*db, page, id);
    } else if (!revision.empty()) {
      current.emplace(Digest::parse(revision), query.string(2));
    } else {
      current.reset();
    }
    lastPage = std::move(page);
    if (current == old)
      continue;
    bool fields = false, expressions = false;
    if (current) {
      auto data = detail::readBinding(id, current->first, decode(current->second));
      if (previous) {
        fields = previous->metadata != data.metadata;
        // A body edit already has a revision event. Record identity-only
        // changes separately, never as user metadata or recompiled code.
        expressions =
            old->first == current->first && previous->expressionIDs != data.expressionIDs;
      }
      previous = std::move(data);
    } else {
      previous.reset();
    }
    result.push_back({query.number(0), old ? std::optional(old->first) : std::nullopt,
                      current ? std::optional(current->first) : std::nullopt, fields,
                      expressions});
    old = current;
  }
  std::reverse(result.begin(), result.end());
  return result;
}

Snapshot Store::commonAncestor(SnapshotID left, SnapshotID right) const {
  return commonAncestor(left, right, {});
}

std::vector<SnapshotID> Store::mergeParents(SnapshotID snapshot) const {
  std::lock_guard lock(mutex);
  Statement query(*db, "SELECT parent FROM merge_parents WHERE snapshot=? ORDER BY parent");
  query.integer(1, snapshot);
  std::vector<SnapshotID> result;
  while (query.step())
    result.push_back(query.number(0));
  return result;
}

Snapshot Store::commonAncestor(SnapshotID left, SnapshotID right,
                               std::span<const SnapshotID> merged) const {
  SnapshotID number;
  {
    std::lock_guard lock(mutex);
    // Include successful merges already staged in this draft. A common
    // ancestor is maximal iff it is not the parent of another common one.
    // Criss-cross histories can have two incomparable best bases. Picking
    // either by commit number can silently drop a change made on the other.
    std::string sql = "WITH RECURSIVE a(id) AS (SELECT id FROM snapshots WHERE id IN (?1";
    for (size_t i = 0; i < merged.size(); ++i)
      sql += ",?" + std::to_string(i + 3);
    sql += R"sql()
        UNION SELECT parent FROM snapshots JOIN a USING(id) WHERE parent IS NOT NULL
        UNION SELECT parent FROM merge_parents JOIN a ON snapshot=a.id
      ), b(id) AS (
        SELECT id FROM snapshots WHERE id=?2
        UNION SELECT parent FROM snapshots JOIN b USING(id) WHERE parent IS NOT NULL
        UNION SELECT parent FROM merge_parents JOIN b ON snapshot=b.id
      ), common(id) AS (SELECT id FROM a JOIN b USING(id))
      SELECT id FROM common
      EXCEPT SELECT parent FROM snapshots JOIN common USING(id)
      EXCEPT SELECT parent FROM merge_parents JOIN common ON snapshot=common.id
      LIMIT 2
    )sql";
    Statement query(*db, sql.c_str());
    query.integer(1, left).integer(2, right);
    for (size_t i = 0; i < merged.size(); ++i)
      query.integer(i + 3, merged[i]);
    if (!query.step())
      throw Error("merge", "no common ancestor");
    number = query.number(0);
    if (query.step())
      throw Error("conflict", "multiple incomparable merge bases");
  }
  return snapshot(number);
}

std::vector<Dependency> Store::dependents(SnapshotID number, NodeID id) const {
  std::unique_lock lock(mutex);
  if (Statement(*db, "SELECT 1 FROM snapshot_pages WHERE snapshot=? LIMIT 1")
          .integer(1, number)
          .step()) {
    lock.unlock();
    return snapshot(number).dependents(id);
  }
  Statement query(*db, R"sql(
    SELECT b.node,e.kind FROM edges e JOIN bindings b ON b.revision=e.revision
    WHERE e.target=? AND b.snapshot=?
  )sql");
  query.text(1, id.str()).integer(2, number);
  std::vector<Dependency> result;
  while (query.step())
    result.push_back({NodeID::parse(query.string(0)), dependencyKind(query.string(1))});
  std::sort(result.begin(), result.end());
  return result;
}

Digest Store::putBlob(std::string_view bytes) {
  auto key = hash("blob", bytes);
  std::lock_guard lock(mutex);
  Statement(*db, "INSERT OR IGNORE INTO blobs(hash,data) VALUES(?,?)")
      .text(1, key.hex())
      .blob(2, bytes)
      .run();
  return key;
}
std::string Store::blob(Digest id) const {
  std::string data;
  {
    std::lock_guard lock(mutex);
    data = db->readBlob(id.hex());
  }
  if (hash("blob", data) != id)
    throw Error("corrupt", "blob digest mismatch");
  return data;
}

} // namespace graphc
