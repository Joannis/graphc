#include "../TestStore.h"
#include "graphc/Graph/Archive.h"
#include <algorithm>
#include <future>
#include <gtest/gtest.h>
#include <random>
#include <sqlite3.h>

namespace graphc::test {
namespace {

NodeID key(int i) { return NodeID::named("page." + std::to_string(i)); }
Node item(int i, int value, std::vector<Dependency> dependencies = {},
          Value meta = Object{}) {
  return Node(key(i), NodeKind::Constant, Object{{"value", value}}, std::move(dependencies),
              std::move(meta));
}
Snapshot seed(Store &store, int count) {
  auto tx = store.begin();
  for (int i = 0; i < count; ++i)
    tx.put(item(i, i));
  return tx.commit();
}

int64_t sql(const TemporaryStore &tmp, const char *query) {
  sqlite3 *conn = nullptr;
  if (sqlite3_open(tmp.file.c_str(), &conn) != SQLITE_OK)
    throw Error("database", "cannot open test fixture");
  int64_t result = -1;
  auto read = [](void *out, int, char **values, char **) -> int {
    *static_cast<int64_t *>(out) = std::stoll(values[0]);
    return 0;
  };
  auto rc = sqlite3_exec(conn, query, read, &result, nullptr);
  sqlite3_close(conn);
  if (rc != SQLITE_OK)
    throw Error("database", query);
  return result;
}

TEST(Pages, SparseEditsSharePagesAcrossCommitsAndKeepOldViewsAlive) {
  TemporaryStore tmp;
  auto original = [&] {
    Store store(tmp.file);
    auto seedView = seed(store, 4200);
    auto view = store.head();
    EXPECT_EQ(view.digest(), seedView.digest());
    return view;
  }();
  EXPECT_EQ(original.size(), 4200u);
  EXPECT_EQ(original.at(key(37)).revision, item(37, 37).revision);
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM binding_pages"), 5);
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM bindings"), 0);
  Store store(tmp.file);
  store.branch("old", original.id());
  auto draft = store.begin();
  draft.put(item(37, 42, {{key(3), DependencyKind::Resource}}));
  auto preview = draft.preview();
  auto fork = draft.fork();
  fork.erase(key(3));
  EXPECT_THROW(fork.preview(), Error);
  fork.erase(key(37));
  EXPECT_TRUE(fork.preview().dependents(key(3)).empty());
  EXPECT_EQ(preview.dependents(key(3)).size(), 1u);
  EXPECT_EQ(preview.changesFrom(original), std::vector{key(37)});
  auto committed = draft.commit();
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM binding_pages"), 6);
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM snapshot_pages"), 10);
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM revisions"), 4201);
  EXPECT_EQ(committed.digest(), preview.digest());
  EXPECT_EQ(committed.at(key(37)).revision, preview.at(key(37)).revision);
  EXPECT_TRUE(original.dependents(key(3)).empty());
  EXPECT_EQ(original.at(key(37)).revision, item(37, 37).revision);
  EXPECT_EQ(store.dependents(committed.id(), key(3)), preview.dependents(key(3)));
  EXPECT_EQ(store.head("old").digest(), original.digest());
  EXPECT_THROW(fork.commit(), Error);
  auto rename = store.begin();
  rename.put(item(37, 42, {{key(3), DependencyKind::Resource}}, Object{{"name", "renamed"}}));
  auto named = rename.commit();
  EXPECT_EQ(named.digest(), committed.digest());
  EXPECT_EQ(named.changesFrom(committed), std::vector{key(37)});
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM binding_pages"), 7);
  Store restart(tmp.file);
  EXPECT_EQ(restart.head().at(key(37)).metadata.at("name").string(), "renamed");
  auto history = restart.nodeHistory(named.id(), key(37));
  ASSERT_EQ(history.size(), 3u);
  EXPECT_TRUE(history[0].metadataChanged);
  EXPECT_FALSE(history[1].metadataChanged);
  EXPECT_EQ(history[1].previous, original.at(key(37)).revision);
  EXPECT_FALSE(history[2].previous);
}

TEST(Pages, ThresholdCrossingDuplicatedRevisionsAndDeletionHistory) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto seedView = seed(store, 1022);
  auto update = store.begin();
  for (int i = 1022; i < 1025; ++i)
    update.put(item(i, 42, {{key(999), DependencyKind::Implementation}}));
  auto first = update.commit();
  EXPECT_EQ(store.head().dependents(key(999)).size(), 3u);
  auto edit = store.begin();
  edit.erase(key(1023));
  edit.put(item(1022, 1));
  edit.erase(key(2));
  edit.put(item(1025, 42, {{key(999), DependencyKind::Implementation}}));
  auto next = edit.preview();
  EXPECT_EQ(next.dependents(key(999)).size(), 2u);
  EXPECT_EQ(next.select({NodeKind::Constant}).size(), 1024u);
  EXPECT_EQ(next.changesFrom(store.head()).size(), 4u);
  EXPECT_EQ(next.changesFrom(seedView).size(), 4u);
  auto second = edit.commit();
  Store reopen(tmp.file);
  EXPECT_TRUE(reopen.head().changesFrom(next).empty());
  EXPECT_EQ(reopen.snapshot(first.id()).dependents(key(999)).size(), 3u);
  EXPECT_EQ(reopen.head().dependents(key(999)), next.dependents(key(999)));
  auto history = reopen.nodeHistory(second.id(), key(2));
  ASSERT_EQ(history.size(), 2u);
  EXPECT_EQ(history[0].snapshot, second.id());
  EXPECT_FALSE(history[0].revision);
  EXPECT_EQ(history[1].snapshot, seedView.id());
  auto remove = reopen.begin();
  for (auto &[id, node] : second.nodes())
    remove.erase(id);
  EXPECT_TRUE(remove.commit().nodes().empty());
  EXPECT_EQ(reopen.head().size(), 0u);
}

TEST(Pages, RandomEditsMatchIndependentFullReconstructionAndArchive) {
  TemporaryStore tmp;
  Store store(tmp.file);
  seed(store, 2100);
  auto start = store.head();
  Bindings truth = start.nodes();
  std::mt19937 rng(741);
  for (int step = 0; step < 8; ++step) {
    auto draft = store.begin();
    for (int j = 0; j < 80; ++j) {
      auto id = key(rng() % 2600);
      if (rng() % 2 && truth.erase(id)) {
        draft.erase(id);
      } else {
        auto node =
            std::make_shared<Node>(id, NodeKind::Constant, Object{{"v", rng()}},
                                   std::vector<Dependency>{}, Object{{"role", rng()}});
        draft.put(*node);
        truth[id] = node;
      }
    }
    auto written = draft.commit();
    Store independent(":memory:");
    auto full = independent.begin();
    for (auto &[id, node] : truth)
      full.put(*node);
    EXPECT_EQ(written.digest(), full.preview().digest());
    EXPECT_EQ(store.head().digest(), written.digest());
    EXPECT_TRUE(store.head().changesFrom(full.preview()).empty());
  }
  auto exported = tmp.dir / "program.gcs";
  auto digest = writeArchive(store.head(), exported);
  Store other(":memory:");
  auto transfer = readArchive(other, exported, digest);
  auto copied = transfer.draft.commit();
  EXPECT_EQ(copied.digest(), store.head().digest());
  EXPECT_TRUE(other.head().changesFrom(store.head()).empty());
}

TEST(Pages, LazyReadsAreSafeDuringFullMaterialization) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto seedView = seed(store, 2050);
  auto edge = store.begin();
  edge.put(item(37, 42, {{key(9), DependencyKind::Interface}}));
  edge.commit();
  auto view = store.head();
  auto &before = view.incoming(key(9));
  std::vector<std::future<void>> readers;
  for (int i = 0; i < 4; ++i)
    readers.push_back(std::async(std::launch::async, [&, i] {
      for (int n = i; n < 2050; n += 4) {
        EXPECT_EQ(view.at(key(n)).payload.at("value").integer(), n == 37 ? 42 : n);
        EXPECT_EQ(view.incoming(key(n)).size(), n == 9 ? 1u : 0u);
      }
    }));
  EXPECT_EQ(view.nodes().size(), seedView.size());
  for (auto &reader : readers)
    reader.get();
  EXPECT_EQ(view.incoming(key(9)), before);
  auto next = store.begin();
  next.put(item(9, 0));
  sql(tmp, "CREATE TRIGGER stop BEFORE UPDATE ON roots "
           "BEGIN SELECT RAISE(ABORT,'injected error'); END");
  EXPECT_THROW(next.commit(), Error);
  EXPECT_EQ(store.head().digest(), view.digest());
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM binding_pages"), 4);
}

TEST(Pages, LogicalByteThresholdCountsCopiesAndMetadataAcrossDrafts) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto data = std::string(500 * 1024, 'x');
  auto node = [&](int i, const std::string &name) {
    return Node(key(i), NodeKind::Constant, Object{{"value", data}}, {},
                Object{{"name", name}});
  };
  auto first = node(1, "");
  EXPECT_EQ(first.encodedBytes(), first.canonical().size() + encode(first.metadata).size());
  auto tx = store.begin();
  tx.put(first);
  tx.put(node(2, ""));
  auto small = tx.commit();
  EXPECT_FALSE(small.revisionOf(key(0)));
  EXPECT_EQ(small.revisionOf(key(2)), first.revision);
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM binding_pages"), 0);
  auto edit = store.begin();
  auto named = node(2, std::string(32 * 1024, 'y'));
  edit.put(named);
  auto large = edit.commit();
  EXPECT_EQ(large.digest(), small.digest());
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM binding_pages"), 1);
  EXPECT_EQ(sql(tmp, "SELECT count(*) FROM revisions"), 1);
  ASSERT_EQ(sql(tmp, "SELECT count(*) FROM page_notes"), 1);
  const auto left = encode((first.id < named.id ? first : named).bindingData()).size();
  const auto right = encode((first.id < named.id ? named : first).bindingData()).size();
  EXPECT_EQ(sql(tmp, "SELECT length(data) FROM page_notes"), left + right + 8);
  const auto prefixes = "SELECT count(*) FROM page_notes WHERE hex(substr(data,1,4))="
                        "printf('%08X'," +
                        std::to_string(left) + ") AND hex(substr(data," +
                        std::to_string(5 + left) + ",4))=printf('%08X'," +
                        std::to_string(right) + ")";
  EXPECT_EQ(sql(tmp, prefixes.c_str()), 1);
  Store again(tmp.file);
  auto view = again.head();
  EXPECT_EQ(view.at(key(1)).metadata, first.metadata);
  EXPECT_EQ(view.at(key(2)).metadata, named.metadata);
  EXPECT_EQ(view.revisionOf(key(1)), first.revision);
  EXPECT_EQ(view.revisionOf(key(2)), first.revision);
  EXPECT_FALSE(view.revisionOf(key(3)));
  EXPECT_EQ(view.changesFrom(again.snapshot(small.id())), std::vector{key(2)});
  auto draft = again.begin();
  draft.erase(key(1));
  draft.put(item(2, 42));
  draft.put(first);
  draft.put(item(3, 43));
  auto changed = draft.preview();
  EXPECT_EQ(changed.revisionOf(key(1)), first.revision);
  EXPECT_EQ(changed.revisionOf(key(2)), item(2, 42).revision);
  EXPECT_EQ(changed.revisionOf(key(3)), item(3, 43).revision);
  draft.erase(key(1));
  EXPECT_FALSE(draft.preview().revisionOf(key(1)));
  EXPECT_TRUE(view.revisionOf(key(1)));
  EXPECT_TRUE(changed.revisionOf(key(1)));
}

TEST(Pages, DetectManifestPayloadAndMetadataCorruption) {
  for (auto patch : {"UPDATE binding_pages SET kinds=zeroblob(length(kinds))",
                     "UPDATE binding_pages SET pairs=zeroblob(length(pairs))",
                     "DELETE FROM snapshot_pages", "UPDATE revisions SET payload=X'00'",
                     "UPDATE page_notes SET data=X'00'"}) {
    TemporaryStore tmp;
    Store store(tmp.file);
    seed(store, 1100);
    sql(tmp, patch);
    EXPECT_THROW((void)store.head().nodes(), Error) << patch;
  }
}

} // namespace
} // namespace graphc::test
