#include "../TestStore.h"
#include <gtest/gtest.h>
#include <random>
#include <set>
#include <sqlite3.h>

namespace graphc::test {
namespace {
using enum DependencyKind;
const auto A = NodeID::named("A"), B = NodeID::named("B"), C = NodeID::named("C"),
           D = NodeID::named("D");

Node make(NodeID id, int value, std::vector<Dependency> edges = {}) {
  return Node(id, NodeKind::Type, Object{{"value", value}}, std::move(edges));
}

TEST(Store, RestartReverseEdgesAndBranches) {
  TemporaryStore tmp;
  Digest digest, blob;
  SnapshotID number;
  std::string binary("a\0\xff", 3);
  {
    Store store(tmp.file);
    auto tx = store.begin();
    tx.put(make(A, 1, {{B, Implementation}, {B, Layout}}));
    tx.put(make(B, 2));
    auto snapshot = tx.commit();
    digest = snapshot.digest();
    number = snapshot.id();
    store.branch("edit", number);
    blob = store.putBlob(binary);
    EXPECT_EQ(store.putBlob(binary), blob);
    EXPECT_EQ(store.blob(store.putBlob("")), "");
  }
  Store store(tmp.file);
  EXPECT_EQ(store.blob(blob), binary);
  EXPECT_EQ(store.head().digest(), digest);
  EXPECT_EQ(store.head("edit").id(), number);
  EXPECT_EQ(store.dependents(number, B), store.head().dependents(B));
  EXPECT_EQ(store.dependents(number, B).size(), 2u);
  auto edit = store.begin("edit");
  edit.erase(A);
  auto after = edit.commit();
  EXPECT_TRUE(store.dependents(after.id(), B).empty());
  EXPECT_EQ(store.dependents(number, B).size(), 2u);
  EXPECT_EQ(store.head().id(), number);
  EXPECT_EQ(store.history("edit"), (std::vector<SnapshotID>{after.id(), number, 1}));
  EXPECT_THROW(store.branch("edit", number), Error);
  EXPECT_THROW(store.branch("other", 9000), Error);
  EXPECT_THROW(store.head("missing"), Error);
  EXPECT_THROW(store.snapshot(9000), Error);
}

TEST(Store, ReadOnlyPeerSeesOnlyCommittedSnapshots) {
  TemporaryStore tmp;
  Store store(tmp.file);
  const auto initial = store.headID();
  auto peer = store.openReadOnlyPeer();
  ASSERT_TRUE(peer);
  EXPECT_TRUE(peer->containsSnapshot(initial));

  auto tx = store.begin();
  tx.put(make(A, 1));
  EXPECT_FALSE(peer->containsSnapshot(initial + 1));
  EXPECT_FALSE(peer->snapshot(initial).find(A));
  auto committed = tx.commit();
  EXPECT_TRUE(peer->containsSnapshot(committed.id()));
  EXPECT_EQ(peer->snapshot(committed.id()).at(A).revision, committed.at(A).revision);
  EXPECT_FALSE(peer->snapshot(initial).find(A));
  EXPECT_THROW(peer->putBlob("not writable"), Error);
  EXPECT_FALSE(Store(":memory:").openReadOnlyPeer());
}

TEST(Store, BindingHistoryFollowsOnlyTheSelectedBranchAndTracksDeletions) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto main = store.begin();
  main.put(make(A, 1));
  auto first = main.commit();
  store.branch("side", first.id());
  auto unrelated = store.begin();
  unrelated.put(make(B, 1));
  unrelated.commit();
  auto side = store.begin("side");
  side.put(make(A, 99));
  auto other = side.commit();
  auto rename = store.begin();
  rename.put(Node(A, NodeKind::Type, Object{{"value", 1}}, {}, Object{{"name", "renamed"}}));
  auto meta = rename.commit();
  auto change = store.begin();
  change.put(make(A, 2));
  auto update = change.commit();
  auto remove = store.begin();
  remove.erase(A);
  auto deleted = remove.commit();
  auto restore = store.begin();
  restore.put(make(A, 1));
  auto end = restore.commit();
  Store restarted(tmp.file);
  auto revisions = restarted.nodeHistory(restarted.headID(), A);
  ASSERT_EQ(revisions.size(), 5u);
  EXPECT_EQ(revisions[0].snapshot, end.id());
  EXPECT_EQ(revisions[0].revision, first.at(A).revision);
  EXPECT_FALSE(revisions[0].previous);
  EXPECT_EQ(revisions[1].snapshot, deleted.id());
  EXPECT_EQ(revisions[1].previous, update.at(A).revision);
  EXPECT_FALSE(revisions[1].revision);
  EXPECT_EQ(revisions[2].snapshot, update.id());
  EXPECT_NE(revisions[2].revision, revisions[2].previous);
  EXPECT_TRUE(revisions[2].metadataChanged);
  EXPECT_EQ(revisions[3].snapshot, meta.id());
  EXPECT_EQ(revisions[3].revision, revisions[3].previous);
  EXPECT_TRUE(revisions[3].metadataChanged);
  EXPECT_EQ(revisions[4].snapshot, first.id());
  EXPECT_FALSE(revisions[4].metadataChanged);
  auto branch = restarted.nodeHistory(restarted.headID("side"), A);
  ASSERT_EQ(branch.size(), 2u);
  EXPECT_EQ(branch.front().snapshot, other.id());
  EXPECT_EQ(branch.back().snapshot, first.id());
  EXPECT_TRUE(restarted.nodeHistory(other.id(), B).empty());
  EXPECT_THROW(restarted.nodeHistory(9000, A), Error);
  EXPECT_THROW(restarted.history(9000), Error);
}

TEST(Store, SnapshotIsolationAtomicValidationAndConflict) {
  TemporaryStore tmp;
  Store first(tmp.file), second(tmp.file);
  auto tx = first.begin(), stale = second.begin();
  tx.put(make(A, 1, {{B, Implementation}}));
  EXPECT_THROW(tx.commit(), Error);
  EXPECT_TRUE(second.head().nodes().empty());
  tx.put(make(B, 1));
  auto preview = tx.preview();
  tx.put(make(B, 2));
  EXPECT_EQ(preview.at(B).payload.at("value").integer(), 1);
  EXPECT_TRUE(second.head().nodes().empty());
  auto committed = tx.commit();
  EXPECT_EQ(second.head().digest(), committed.digest());
  EXPECT_TRUE(stale.base().nodes().empty());
  stale.put(make(C, 3));
  try {
    stale.commit();
    FAIL();
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "conflict");
  }
  EXPECT_THROW(tx.commit(), Error);
  EXPECT_THROW(tx.put(make(A, 3)), Error);
  auto invalid = second.begin();
  invalid.erase(B);
  EXPECT_THROW(invalid.commit(), Error);
  EXPECT_EQ(first.head().id(), committed.id());
  EXPECT_EQ(first.history().size(), 2u);
  EXPECT_THROW(invalid.put(Node(A, NodeKind::Module, Object{})), Error);
}

TEST(Store, CyclesHaveStableTransitiveFingerprints) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(make(A, 1, {{B, Implementation}}));
  tx.put(make(B, 2, {{A, Implementation}, {B, Implementation}, {C, Implementation}}));
  tx.put(make(C, 3));
  tx.put(make(D, 4, {{A, Interface}}));
  auto before = tx.commit();
  auto previous = before.resolved();
  EXPECT_EQ(store.head().resolved(), previous);
  EXPECT_NE(previous.at(A), previous.at(B));
  auto edit = store.begin();
  edit.put(make(C, 5));
  auto after = edit.commit();
  auto updated = after.resolved();
  EXPECT_EQ(before.at(A).revision, after.at(A).revision);
  for (auto id : {A, B, C})
    EXPECT_NE(updated.at(id), previous.at(id));
  EXPECT_EQ(updated.at(D), previous.at(D));
  EXPECT_EQ(store.snapshot(before.id()).resolved(), previous);
}

TEST(Store, RandomSCCInvalidationAgreesWithReachability) {
  Store store(":memory:");
  auto tx = store.begin();
  std::mt19937 random(0x5cc);
  std::vector<NodeID> ids;
  for (int i = 0; i < 40; ++i)
    ids.push_back(NodeID::named(std::to_string(i)));
  std::map<NodeID, std::vector<Dependency>> edges;
  for (auto id : ids) {
    for (unsigned i = 0, count = random() % 5; i < count; ++i)
      edges[id].push_back(
          {ids[random() % ids.size()], random() % 3 ? Implementation : Interface});
    tx.put(Node(id, NodeKind::Type, Object{{"value", 1}, {"interface", "v1"}}, edges[id]));
  }
  auto base = tx.commit().resolved();
  for (auto leaf : ids) {
    for (bool changeInterface : {false, true}) {
      auto edit = store.begin();
      edit.put(Node(leaf, NodeKind::Type,
                    Object{{"value", 2}, {"interface", changeInterface ? "v2" : "v1"}},
                    edges[leaf]));
      auto updated = edit.preview().resolved();
      // Independent fixed-point oracle. Only implementation reads transitively
      // propagate and an interface edge reads exactly its target's projection.
      std::set<NodeID> changed{leaf};
      size_t previous = 0;
      while (previous != changed.size()) {
        previous = changed.size();
        for (auto &[id, dependencies] : edges)
          for (auto edge : dependencies)
            if ((edge.kind == Implementation && changed.contains(edge.target)) ||
                (edge.kind == Interface && changeInterface && edge.target == leaf))
              changed.insert(id);
      }
      for (auto id : ids)
        EXPECT_EQ(base.at(id) != updated.at(id), changed.contains(id))
            << leaf.str() << " -> " << id.str();
    }
  }
}

TEST(Store, MetadataAndRollbackDoNotAffectSemantics) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto tx = store.begin();
  tx.put(make(A, 1));
  auto before = tx.commit();
  auto rename = store.begin();
  rename.put(
      Node(A, NodeKind::Type, before.at(A).payload, {}, Object{{"provenance", "agent"}}));
  auto after = rename.commit();
  EXPECT_NE(after.id(), before.id());
  EXPECT_EQ(after.digest(), before.digest());
  EXPECT_EQ(store.head().at(A).metadata.at("provenance").string(), "agent");
  EXPECT_TRUE(before.at(A).metadata.object().empty());

  sqlite3 *db = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &db), SQLITE_OK);
  ASSERT_EQ(sqlite3_exec(db,
                         "CREATE TRIGGER stop BEFORE UPDATE ON roots "
                         "BEGIN SELECT RAISE(ABORT,'injected error'); END",
                         nullptr, nullptr, nullptr),
            SQLITE_OK);
  sqlite3_close(db);
  auto aborted = store.begin();
  aborted.put(make(A, 2));
  EXPECT_THROW(aborted.commit(), Error);
  EXPECT_EQ(store.head().id(), after.id());
  EXPECT_THROW(store.snapshot(after.id() + 1), Error);
}

TEST(Store, RejectCorruptBlobsRevisionsAndFutureSchemas) {
  TemporaryStore tmp;
  Digest blob;
  {
    Store store(tmp.file);
    auto tx = store.begin();
    tx.put(make(A, 1));
    tx.commit();
    blob = store.putBlob("real");
  }
  auto execute = [&](const char *sql) {
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
  };
  execute("UPDATE blobs SET data=X'00'; UPDATE revisions SET payload=X'00'");
  {
    Store store(tmp.file);
    EXPECT_THROW(store.blob(blob), Error);
    EXPECT_THROW(store.head(), Error);
  }
  execute("PRAGMA user_version=9999");
  EXPECT_THROW((void)Store(tmp.file), Error);
}
TEST(Store, ImmutableViewsAndIndexesFollowWritesAndChangeOfConnection) {
  TemporaryStore tmp;
  Store reader(tmp.file), writer(tmp.file);
  auto tx = writer.begin();
  tx.put(make(A, 1, {{B, Implementation}}));
  tx.put(make(B, 2));
  auto first = tx.preview();
  EXPECT_EQ(first.id(), 0);
  EXPECT_EQ(&tx.preview().nodes(), &first.nodes());
  EXPECT_EQ(first.dependents(B).size(), 1u);
  auto fork = tx.fork();
  fork.put(make(A, 3));
  EXPECT_TRUE(fork.preview().dependents(B).empty());
  EXPECT_EQ(tx.preview().dependents(B), first.dependents(B));
  tx.commit();
  auto before = reader.head();
  EXPECT_EQ(&reader.head().nodes(), &before.nodes());
  auto rename = writer.begin();
  rename.put(Node(B, NodeKind::Type, before.at(B).payload, {}, Object{{"name", "new"}}));
  auto named = rename.commit();
  auto after = reader.head();
  EXPECT_EQ(before.digest(), after.digest());
  EXPECT_EQ(after.id(), named.id());
  EXPECT_NE(after.id(), before.id());
  EXPECT_EQ(after.at(B).metadata.at("name").string(), "new");
  EXPECT_TRUE(before.at(B).metadata.object().empty());
  sqlite3 *raw = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &raw), SQLITE_OK);
  ASSERT_EQ(
      sqlite3_exec(raw, "UPDATE revisions SET payload=X'00'", nullptr, nullptr, nullptr),
      SQLITE_OK);
  sqlite3_close(raw);
  EXPECT_THROW(reader.head(), Error);
  EXPECT_EQ(before.at(A).payload.at("value").integer(), 1);
}
} // namespace
} // namespace graphc::test
