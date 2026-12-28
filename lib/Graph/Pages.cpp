#include "Pages.h"
#include "Binding.h"
#include "Hasher.h"
#include "Search.h"
#include <algorithm>
#include <cstring>

namespace graphc::detail {
namespace {
constexpr size_t Width = 48;
constexpr size_t NoteBudget = 4 * 1024 * 1024;

std::string_view bytes(const auto &value) {
  return {reinterpret_cast<const char *>(value.bytes.data()), value.bytes.size()};
}
template <typename T> T unpack(const char *source) {
  T value;
  std::memcpy(value.bytes.data(), source, value.bytes.size());
  return value;
}

[[noreturn]] void corrupt() { throw Error("corrupt", "invalid snapshot page"); }

void dangling(NodeID source, NodeID target) {
  throw Error("dangling", "unresolved dependency " + target.str(), source.str());
}

std::string notesBytes(const std::vector<std::string> &notes) {
  size_t total_size = 0;
  for (const auto &note : notes) {
    total_size += 4 + note.size();
  }
  std::string result;
  result.reserve(total_size);
  for (const auto &note : notes) {
    const auto size = note.size();
    const char prefix[] = {static_cast<char>((size >> 24) & 255),
                           static_cast<char>((size >> 16) & 255),
                           static_cast<char>((size >> 8) & 255),
                           static_cast<char>(size & 255)};
    result.append(prefix, sizeof prefix);
    result.append(note);
  }
  return result;
}
} // namespace

struct Pages::Page {
  std::string pairs, kinds;
  Digest key, notesKey;
  // Empty only before the first metadata read. Guarded by db->mutex.
  std::vector<std::string> notes;

  size_t size() const { return kinds.size(); }
  NodeID id(size_t n) const { return unpack<NodeID>(pairs.data() + Width * n); }
  Digest revision(size_t n) const { return unpack<Digest>(pairs.data() + Width * n + 16); }
  NodeKind kind(size_t n) const { return static_cast<NodeKind>(kinds[n]); }
  size_t lower(NodeID target) const {
    size_t lo = 0, hi = size();
    while (lo < hi) {
      auto mid = (lo + hi) / 2;
      if (id(mid) < target)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo;
  }
  Digest identity() const {
    Hasher h("binding-page");
    h.update(pairs);
    h.update(kinds);
    h.update(bytes(notesKey));
    return h.finish();
  }
  void read(const Statement &row) {
    key = Digest::parse(row.string(0));
    pairs = row.string(1);
    kinds = row.string(2);
    notesKey = Digest::parse(row.string(3));
    if (size() == 0 || size() > Capacity || pairs.size() != Width * size() ||
        key != identity())
      corrupt();
    for (size_t i = 0; i < size(); ++i)
      if (kind(i) > NodeKind::Environment || (i && id(i - 1) >= id(i)))
        corrupt();
  }
  template <class Consume> void readNotes(Database &db, Consume consume) const {
    auto statement = db.cached("SELECT data FROM page_notes WHERE hash=?");
    if (!statement->text(1, notesKey.hex()).step())
      corrupt();
    auto buffer = statement->string(0);
    if (hash("binding-notes", buffer) != notesKey)
      corrupt();
    std::string_view input(buffer);
    for (size_t i = 0; i < size(); ++i) {
      if (input.size() < 4)
        corrupt();
      size_t length = 0;
      for (unsigned char byte : input.substr(0, 4))
        length = (length << 8) | byte;
      input.remove_prefix(4);
      if (length > input.size())
        corrupt();
      consume(i, input.substr(0, length));
      input.remove_prefix(length);
    }
    if (!input.empty())
      corrupt();
  }

  const std::string &metadata(Database &db, size_t index) {
    if (notes.empty()) {
      std::vector<std::string> values;
      values.reserve(size());
      readNotes(db, [&](size_t, std::string_view note) { values.emplace_back(note); });
      notes = std::move(values);
    }
    return notes[index];
  }

  // Retain only the names for discovery, even when the metadata also
  // contains substantial provenance. Each immutable page initializes this
  // index under the shared database mutex and never modifies it again.
  using Names = std::vector<std::pair<size_t, std::string>>;
  std::optional<Names> names;
  const Names &nameTable(Database &db) {
    std::lock_guard lock(db.mutex);
    if (names)
      return *names;
    Names result;
    static const std::string empty = encode(Object{});
    auto append = [&](size_t i, std::string_view note) {
      if (note == empty)
        return;
      auto binding = readBinding(id(i), revision(i), decode(note));
      if (auto *value = binding.metadata.find("name"))
        if (auto *text = std::get_if<std::string>(&value->data))
          result.emplace_back(i, *text);
    };
    if (notes.empty())
      readNotes(db, append);
    else
      for (size_t i = 0; i < notes.size(); ++i)
        append(i, notes[i]);
    return names.emplace(std::move(result));
  }
};

// Split only the pages that contain an edit. A split or a different editing
// history never changes the flat semantic hash.
struct Pages::Writer {
  Pages &result;
  std::shared_ptr<Page> current;
  size_t used = 0;

  void flush() {
    if (!current)
      return;
    current->notesKey = hash("binding-notes", notesBytes(current->notes));
    current->key = current->identity();
    result.directory.emplace_hint(result.directory.end(), current->id(0), current);
    result.fresh.push_back(std::move(current));
    used = 0;
  }
  void append(NodeID id, Digest revision, NodeKind kind, std::string note) {
    if (current && (current->size() == Capacity || used + note.size() > NoteBudget))
      flush();
    if (!current)
      current = std::make_shared<Page>();
    current->pairs.append(bytes(id));
    current->pairs.append(bytes(revision));
    current->kinds.push_back(static_cast<char>(kind));
    used += note.size();
    current->notes.push_back(std::move(note));
  }
  void append(const Node &node) {
    append(node.id, node.revision, node.kind, encode(node.bindingData()));
  }
};

struct Pages::Location {
  Page *page = nullptr;
  size_t index = 0;
  explicit operator bool() const { return page; }
  Digest revision() const { return page->revision(index); }
};

Pages::Location Pages::lookup(NodeID id) const {
  auto it = directory.upper_bound(id);
  if (it == directory.begin())
    return {};
  auto *page = std::prev(it)->second.get();
  auto index = page->lower(id);
  if (index >= page->size() || page->id(index) != id)
    return {};
  return {page, index};
}

void Pages::finish() {
  Hasher snapshot("snapshot");
  std::optional<NodeID> last;
  for (const auto &[first, page] : directory) {
    if ((last && *last >= first) || page->id(0) != first)
      corrupt();
    snapshot.update(page->pairs);
    count += page->size();
    last = page->id(page->size() - 1);
  }
  content = snapshot.finish();
}

std::shared_ptr<Pages> Pages::read(const std::shared_ptr<Database> &db, SnapshotID id) {
  Statement rows(*db, R"sql(
    SELECT p.hash,p.pairs,p.kinds,p.notes,s.first FROM snapshot_pages s
    LEFT JOIN binding_pages p ON p.hash=s.page WHERE s.snapshot=? ORDER BY s.first
  )sql");
  rows.integer(1, id);
  auto pages = std::shared_ptr<Pages>(new Pages(db));
  while (rows.step()) {
    auto page = std::make_shared<Page>();
    page->read(rows);
    pages->directory.emplace_hint(pages->directory.end(), NodeID::parse(rows.string(4)),
                                  std::move(page));
  }
  if (pages->directory.empty())
    return {};
  pages->finish();
  return pages;
}

std::shared_ptr<Pages> Pages::pack(const std::shared_ptr<Database> &db, const Bindings &map) {
  auto pages = std::shared_ptr<Pages>(new Pages(db));
  Writer out{*pages, {}};
  for (const auto &[id, node] : map)
    out.append(*node);
  out.flush();
  pages->finish();
  return pages;
}

void Pages::persist(SnapshotID snapshot) const {
  Statement notes(*db, "INSERT OR IGNORE INTO page_notes VALUES(?,?)");
  Statement contents(*db, "INSERT OR IGNORE INTO binding_pages VALUES(?,?,?,?)");
  for (auto &page : fresh) {
    auto metadata = page->notesKey.hex();
    notes.text(1, metadata).blob(2, notesBytes(page->notes)).run();
    contents.text(1, page->key.hex())
        .blob(2, page->pairs)
        .blob(3, page->kinds)
        .text(4, metadata)
        .run();
  }
  Statement entries(*db, "INSERT INTO snapshot_pages VALUES(?,?,?)");
  for (auto &[id, page] : directory)
    entries.integer(1, snapshot).text(2, id.str()).text(3, page->key.hex()).run();
}

std::optional<Pages::Note> Pages::historical(Database &db, std::string_view page, NodeID id) {
  auto query = db.cached("SELECT hash,pairs,kinds,notes FROM binding_pages WHERE hash=?");
  if (!query->text(1, page).step())
    corrupt();
  Page data;
  data.read(*query);
  auto index = data.lower(id);
  if (index == data.size() || data.id(index) != id)
    return {};
  return Note{data.revision(index), data.metadata(db, index)};
}

std::shared_ptr<Pages> Pages::edit(const Bindings &delta) const {
  auto pages = std::shared_ptr<Pages>(new Pages(db));
  Writer out{*pages, {}};
  auto change = delta.begin();
  {
    std::lock_guard lock(db->mutex);
    for (auto it = directory.begin(); it != directory.end(); ++it) {
      const auto &[first, page] = *it;
      auto next = std::next(it);
      auto isHere = [&] {
        return change != delta.end() &&
               (next == directory.end() || change->first < next->first);
      };
      if (!isHere()) {
        pages->directory.emplace_hint(pages->directory.end(), first, page);
        continue;
      }
      size_t i = 0;
      while (i < page->size() || isHere()) {
        if (isHere() && (i == page->size() || change->first <= page->id(i))) {
          if (i < page->size() && change->first == page->id(i))
            ++i;
          if (const auto &node = change->second) {
            out.append(*node);
            pages->cache.emplace_hint(pages->cache.end(), node->id, node);
            for (auto edge : node->dependencies)
              pages->additions[edge.target].push_back({node->id, edge.kind});
          }
          ++change;
        } else {
          out.append(page->id(i), page->revision(i), page->kind(i), page->metadata(*db, i));
          ++i;
        }
      }
      out.flush();
    }
  }
  pages->finish();
  for (const auto &[id, node] : delta) {
    if (node) {
      for (auto edge : node->dependencies)
        if (!pages->lookup(edge.target))
          dangling(id, edge.target);
    } else {
      for (auto edge : incoming(id))
        if (!delta.contains(edge.target))
          dangling(edge.target, id);
    }
  }
  return pages;
}

const Node *Pages::load(Location where) const {
  auto [page, i] = where;
  auto id = page->id(i);
  if (auto it = cache.find(id); it != cache.end())
    return it->second.get();
  auto query = db->cached("SELECT payload FROM revisions WHERE hash=?");
  if (!query->text(1, where.revision().hex()).step())
    corrupt();
  auto node = std::make_shared<Node>(
      Node::fromBytes(id, query->string(0), decode(page->metadata(*db, i))));
  if (node->revision != where.revision() || node->kind != page->kind(i))
    throw Error("corrupt", "revision hash or kind mismatch", id.str());
  return cache.emplace_hint(cache.end(), id, std::move(node))->second.get();
}

std::optional<Digest> Pages::revisionOf(NodeID id) const {
  // The checked binding pairs are immutable, even during lazy node loads.
  if (auto where = lookup(id))
    return where.revision();
  return {};
}

const Node *Pages::find(NodeID id) const {
  if (ready()) {
    auto it = cache.find(id);
    return it == cache.end() ? nullptr : it->second.get();
  }
  auto where = lookup(id);
  if (!where)
    return nullptr;
  std::lock_guard lock(db->mutex);
  return load(where);
}

const Bindings &Pages::nodes() const {
  if (!ready()) {
    std::lock_guard lock(db->mutex);
    if (!ready()) {
      for (const auto &[id, page] : directory)
        for (size_t i = 0; i < page->size(); ++i)
          load({page.get(), i});
      for (const auto &[id, node] : cache)
        for (auto edge : node->dependencies)
          if (!cache.contains(edge.target))
            dangling(id, edge.target);
      complete.store(true, std::memory_order_release);
    }
  }
  return cache;
}

const std::vector<Dependency> &Pages::incoming(NodeID id) const {
  std::lock_guard lock(db->mutex);
  if (auto it = reverse.find(id); it != reverse.end())
    return it->second;
  std::set<Dependency> users;
  if (auto added = additions.find(id); added != additions.end())
    users.insert(added->second.begin(), added->second.end());
  // Origins are candidates across all historical branches. The immutable
  // manifest selects which references are live in this particular snapshot.
  auto query = db->cached(R"sql(
      SELECT o.node,e.kind,e.revision FROM edges AS e JOIN origins AS o
      ON o.revision=e.revision WHERE e.target=?
  )sql");
  query->text(1, id.str());
  while (query->step()) {
    auto source = NodeID::parse(query->string(0));
    auto where = lookup(source);
    if (where && where.revision() == Digest::parse(query->string(2)))
      users.insert({source, dependencyKind(query->string(1))});
  }
  return reverse.try_emplace(id, users.begin(), users.end()).first->second;
}

std::vector<NodeID> Pages::select(std::initializer_list<NodeKind> kinds) const {
  std::vector<NodeID> ids;
  for (const auto &[first, page] : directory)
    for (size_t i = 0; i < page->size(); ++i)
      if (kinds.size() == 0 ||
          std::find(kinds.begin(), kinds.end(), page->kind(i)) != kinds.end())
        ids.push_back(page->id(i));
  return ids;
}

void Pages::search(Search &query) const {
  for (const auto &[first, page] : directory) {
    if (!query.inRange(first, page->id(page->size() - 1)))
      continue;
    if (query.options.kind &&
        page->kinds.find(static_cast<char>(*query.options.kind)) == std::string::npos)
      continue;
    const auto *names = query.names() ? &page->nameTable(*db) : nullptr;
    size_t index = 0;
    for (size_t i = 0; i < page->size(); ++i) {
      const std::string *label = nullptr;
      if (names && index < names->size() && (*names)[index].first == i)
        label = &(*names)[index++].second;
      if (query.accepts(page->kind(i)))
        query.consider(page->id(i), label);
    }
  }
}

NodeSet Pages::group(NodeKind kind) const {
  Hasher hasher("node-set");
  hasher.update(name(kind));
  size_t count = 0;
  for (const auto &[first, page] : directory) {
    size_t i = 0;
    while (i < page->size()) {
      if (page->kind(i) != kind) {
        ++i;
        continue;
      }
      auto begin = i++;
      while (i < page->size() && page->kind(i) == kind)
        ++i;
      count += i - begin;
      hasher.update(std::string_view(page->pairs).substr(Width * begin, Width * (i - begin)));
    }
  }
  return {hasher.finish(), count};
}

std::optional<Pages::Note> Pages::binding(NodeID id) const {
  auto where = lookup(id);
  if (!where)
    return {};
  std::lock_guard lock(db->mutex);
  return Note{where.revision(), where.page->metadata(*db, where.index)};
}

std::vector<NodeID> Pages::changesFrom(const Pages &other) const {
  std::set<NodeID> candidates;
  auto collect = [&](const Pages &from, const Pages &to) {
    for (const auto &[id, page] : from.directory) {
      auto it = to.directory.find(id);
      if (it != to.directory.end() && page->key == it->second->key)
        continue;
      for (size_t i = 0; i < page->size(); ++i)
        candidates.insert(page->id(i));
    }
  };
  collect(*this, other);
  collect(other, *this);
  std::vector<NodeID> result;
  for (auto id : candidates)
    if (binding(id) != other.binding(id))
      result.push_back(id);
  return result;
}

} // namespace graphc::detail
