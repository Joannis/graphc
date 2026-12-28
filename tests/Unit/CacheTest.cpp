#include "../../lib/Runtime/ExecutableCache.h"
#include "../TestStore.h"
#include "graphc/Cache/Exchange.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Semantics/Function.h"
#include "graphc/Verification/Verification.h"
#include <fstream>
#include <gtest/gtest.h>
#include <sqlite3.h>

namespace graphc::test {
namespace {

TEST(NativeExportCache, HostInputReplacementInvalidatesThePin) {
  TemporaryStore tmp;
  auto tool = tmp.dir / "host-tool";
  auto next = tmp.dir / "replacement";
  std::ofstream(tool) << "old";
  const auto originalTime = std::filesystem::last_write_time(tool);
  Object pinned{{tool.string(), host::executable_cache::localIdentity(tool)}};
  EXPECT_TRUE(host::executable_cache::unchanged(pinned));

  std::ofstream(next) << "new";
  std::filesystem::last_write_time(next, originalTime);
  std::filesystem::rename(next, tool);
  EXPECT_EQ(std::filesystem::last_write_time(tool), originalTime);
  EXPECT_FALSE(host::executable_cache::unchanged(pinned));

  std::filesystem::remove(tool);
  EXPECT_FALSE(host::executable_cache::unchanged(pinned));
}

TEST(CacheExchange, SigningRequiresACommittedSnapshotInTheProducerStore) {
  TemporaryStore tmp;
  auto key = tmp.dir / "worker.gckey";
  auto remote = tmp.dir / "cas";
  CacheExchange::createWorker(key);
  Store source(tmp.file);
  auto id = NodeID::named("draft");
  auto fn = makeFunction(id, Signature{{}, Type::I64}, 42);
  auto tx = source.begin();
  tx.put(fn);
  auto preview = tx.preview();
  Engine producer(source, preview);
  registerSemantics(producer);
  auto result = producer.run("type_check", id);

  auto publish = [&](const Snapshot &view) {
    Engine checked(source, view, CacheMode::LookupOnly);
    registerSemantics(checked);
    EXPECT_EQ(checked.run("type_check", id).output, result.output);
    return CacheExchange::publish(checked, remote, key);
  };
  std::array ids{id};
  EXPECT_THROW(publish(preview), Error);
  EXPECT_THROW(publish(preview.subset(ids)), Error);
  EXPECT_FALSE(std::filesystem::exists(remote));

  // An unrelated database may use the same local snapshot number.
  Store other(":memory:");
  auto foreign = other.begin();
  foreign.put(fn);
  auto theirs = foreign.commit();
  tx.put(makeFunction(id, Signature{{}, Type::I64}, 41));
  auto ours = tx.commit();
  ASSERT_EQ(ours.id(), theirs.id());
  ASSERT_NE(ours.digest(), theirs.digest());
  EXPECT_THROW(publish(theirs), Error);
  EXPECT_THROW(publish(theirs.subset(ids)), Error);
  EXPECT_FALSE(std::filesystem::exists(remote));

  auto publishable = source.begin();
  publishable.put(fn);
  auto committed = publishable.commit();
  // The graph need not remain the latest head to be exportable.
  source.begin().commit();
  EXPECT_EQ(publish(committed).at("snapshot").string(), preview.digest().hex());
  auto selected = committed.subset(ids);
  EXPECT_EQ(publish(selected).at("snapshot").string(), preview.digest().hex());
  EXPECT_EQ(publish(selected.subset(ids)), publish(committed));
  auto unchanged = source.begin();
  EXPECT_THROW(publish(unchanged.preview().subset(ids)), Error);
}

TEST(CacheExchange, ExportRehashesEvictedBlobsBeforeWritingThem) {
  TemporaryStore tmp;
  auto key = tmp.dir / "worker.gckey";
  auto remote = tmp.dir / "cas";
  auto pin = CacheExchange::createWorker(key);
  constexpr size_t length = 11 * 1024 * 1024;
  std::array ids{NodeID::named("a"), NodeID::named("b"), NodeID::named("c")};
  std::vector<Digest> outputs;
  {
    Store producer(tmp.file);
    auto tx = producer.begin();
    for (size_t i = 0; i < ids.size(); ++i)
      for (const auto &node :
           makeFixture(ids[i], Input(std::string(length, static_cast<char>('a' + i)))))
        tx.put(node);
    Engine initial(producer, tx.commit());
    registerFixtures(initial);
    for (auto id : ids)
      outputs.push_back(initial.run("fixture", id).output);
  }
  Store store(tmp.file);
  auto graph = store.head();
  Engine inspection(store, graph, CacheMode::Inspect);
  registerFixtures(inspection);
  EXPECT_EQ(inspection.run("fixture", ids[0]).output, outputs[0]);
  EXPECT_THROW(CacheExchange::publish(inspection, remote, key), Error);
  EXPECT_FALSE(std::filesystem::exists(remote));

  Engine checked(store, graph, CacheMode::LookupOnly);
  registerFixtures(checked);
  for (size_t i = 0; i < ids.size(); ++i)
    ASSERT_EQ(checked.run("fixture", ids[i]).output, outputs[i]);
  ASSERT_EQ(checked.stats("fixture").blobReads, 3u);
  auto receipt = CacheExchange::publish(checked, remote, key);
  EXPECT_EQ(receipt.at("records").integer(), 3);
  auto manifest = Digest::parse(receipt.at("manifest").string());
  Store destination(":memory:");
  auto transfer = CacheExchange::ingest(destination, remote, manifest, pin);
  EXPECT_EQ(transfer.at("inserted").integer(), 3);
  for (size_t i = 0; i < ids.size(); ++i)
    EXPECT_EQ(destination.blob(outputs[i]), std::string(length, static_cast<char>('a' + i)));

  // The third result does not fit in the 32 MiB memo. Change its disk
  // contents between the validated lookup and a second publication.
  sqlite3 *raw = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &raw), SQLITE_OK);
  auto sql = "UPDATE blobs SET data=X'00' WHERE hash='" + outputs.back().hex() + "'";
  ASSERT_EQ(sqlite3_exec(raw, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
  ASSERT_EQ(sqlite3_changes(raw), 1);
  sqlite3_close(raw);
  auto rejected = tmp.dir / "rejected";
  try {
    CacheExchange::publish(checked, rejected, key);
    FAIL() << "signed a changed cache blob";
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "corrupt");
  }
  EXPECT_FALSE(std::filesystem::exists(rejected / manifest.hex()));
  EXPECT_FALSE(std::filesystem::exists(rejected / hash("blob", std::string(1, '\0')).hex()));
}

TEST(CacheExchange, RejectsUnlistedOperationsAndParametersEvenInChildTraces) {
  TemporaryStore tmp;
  auto path = tmp.dir / "test.gckey";
  CacheExchange::createWorker(path);
  Store source(tmp.file);
  auto tx = source.begin();
  auto id = NodeID::named("policy.export");
  tx.put(makeFunction(id, Signature{{}, Type::I64}, 42));
  auto graph = tx.commit();
  auto define = [&](Engine &engine) {
    for (auto query : {"run_test", "launch"})
      engine.define(query, "unlisted", Object{}, [](Context &ctx, NodeID id, const Value &) {
        return ctx.read(id).revision.hex();
      });
    engine.define("verify_behavior", "test", Object{},
                  [](Context &ctx, NodeID id, const Value &args) {
                    return ctx.query(args.at("query").string(), id, true);
                  });
  };
  Engine producer(source, graph);
  define(producer);
  for (auto query : {"run_test", "launch"}) {
    Engine checked(source, graph, CacheMode::LookupOnly);
    define(checked);
    auto params = Object{{"query", query}};
    auto expected = producer.run("verify_behavior", id, params);
    EXPECT_EQ(checked.run("verify_behavior", id, params).output, expected.output);
    EXPECT_THROW(CacheExchange::publish(checked, tmp.dir / "transfer", path), Error);
  }
}

TEST(CacheExchange, TestsOnlyRejectsIneligibleSignedObservationsAtomically) {
  TemporaryStore tmp;
  auto key = tmp.dir / "worker.gckey", remote = tmp.dir / "cas";
  auto pin = CacheExchange::createWorker(key);
  constexpr auto scope = CacheExchange::Scope::TestsOnly;
  auto fn = NodeID::named("subject"), a = NodeID::named("a"), b = NodeID::named("b");
  for (std::string_view status : {"failed", "unknown", "proven", "passed"}) {
    Store source(":memory:"), destination(":memory:");
    auto tx = source.begin();
    tx.put(makeFunction(fn, Signature{{}, Type::I64}, 42));
    for (auto id : {a, b})
      tx.put(makeTest(id, fn, {}, 42));
    auto graph = tx.commit();
    Engine producer(source, graph), checked(source, graph, CacheMode::LookupOnly);

    // Isolate the exchange filter from the actual evaluator. Otherwise a mixed
    // batch could fail on a compiler row before reaching the ineligible test.
    auto rejected = b;
    for (auto *engine : {&producer, &checked})
      engine->define("run_test", "scope-test", Object{},
                     [&](Context &ctx, NodeID id, const Value &) {
                       ctx.read(id);
                       Object details;
                       if (id == rejected && status == "passed")
                         details["replay"] = "recording";
                       return encode(Object{{"subject", fn.str()},
                                            {"status", id == rejected ? status : "passed"},
                                            {"details", std::move(details)}});
                     });
    // The batch is ordered by query digest. Force a valid insertion first.
    if (checked.explain("run_test", a).identity > checked.explain("run_test", b).identity)
      rejected = a;
    for (auto id : {a, b}) {
      producer.run("run_test", id);
      checked.run("run_test", id);
    }
    auto full = CacheExchange::publish(checked, remote, key);
    auto manifest = Digest::parse(full.at("manifest").string());
    EXPECT_THROW(CacheExchange::ingest(destination, remote, manifest, pin, {}, scope), Error);
    EXPECT_EQ(CacheExchange::clear(destination), 0);
    auto filtered = CacheExchange::publish(checked, remote, key, scope);
    EXPECT_EQ(filtered.at("records").integer(), 1);
  }
}

TEST(CacheExchange, MultiplePagesRequirePinnedSignatureEvenForRehashedFiles) {
  TemporaryStore tmp;
  auto key = tmp.dir / "worker.gckey";
  auto remote = tmp.dir / "cas";
  auto pin = CacheExchange::createWorker(key);
  EXPECT_THROW(CacheExchange::createWorker(key), Error);
  Store source(tmp.file);
  auto tx = source.begin();
  for (int i = 0; i < 261; ++i)
    tx.put(makeFunction(NodeID::named(std::to_string(i)), Signature{{}, Type::I64}, i));
  auto graph = tx.commit();
  Engine producer(source, graph);
  Engine checked(source, graph, CacheMode::LookupOnly);
  registerSemantics(producer);
  registerSemantics(checked);
  for (auto &[id, _] : graph.nodes()) {
    auto cold = producer.run("type_check", id);
    EXPECT_EQ(checked.run("type_check", id).output, cold.output);
  }
  EXPECT_THROW(CacheExchange::publish(producer, remote, key), Error);
  auto published = CacheExchange::publish(checked, remote, key);
  EXPECT_EQ(published.at("records").integer(), 261);
  EXPECT_EQ(CacheExchange::publish(checked, remote, key), published);
  auto id = Digest::parse(published.at("manifest").string());
  Store destination(":memory:");
  auto file = remote / id.hex();
  std::ifstream input(file, std::ios::binary);
  std::string envelope(std::istreambuf_iterator<char>{input}, {});
  ASSERT_GT(envelope.size(), 96u);
  envelope[32] ^= 1;
  auto fake = hash("cache-attestation", envelope);
  std::ofstream(remote / fake.hex(), std::ios::binary) << envelope;
  try {
    CacheExchange::ingest(destination, remote, fake, pin);
    FAIL() << "accepted a forged attestation";
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "attestation");
  }
  auto received = CacheExchange::ingest(destination, remote, id, pin);
  EXPECT_EQ(received.at("inserted").integer(), 261);
  EXPECT_TRUE(destination.head().nodes().empty());
  Engine consumer(destination, graph);
  registerSemantics(consumer);
  for (auto &[uuid, _] : graph.nodes())
    EXPECT_EQ(consumer.run("type_check", uuid).output,
              checked.run("type_check", uuid).output);
  EXPECT_EQ(consumer.stats("type_check").executions, 0u);
  EXPECT_EQ(consumer.stats("type_check").reused, 261u);
}
} // namespace
} // namespace graphc::test
