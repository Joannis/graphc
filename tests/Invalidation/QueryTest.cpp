#include "graphc/Query/Query.h"
#include "../TestStore.h"
#include <gtest/gtest.h>
#include <random>
#include <sqlite3.h>

namespace graphc::test {
namespace {

const NodeID A = NodeID::named("app"), B = NodeID::named("leaf"),
             C = NodeID::named("unrelated");

Node constant(NodeID id, int value, std::string type = "i64") {
  return Node(id, NodeKind::Constant,
              Object{{"value", value}, {"interface", std::move(type)}});
}
Snapshot setup(Store &store) {
  auto tx = store.begin();
  tx.put(Node(A, NodeKind::Module, Object{}, {{B, DependencyKind::Implementation}}));
  tx.put(constant(B, 1));
  tx.put(constant(C, 100));
  return tx.commit();
}

void define(Engine &engine, std::string version = "1", Value env = {}) {
  engine.define("parity", version, env, [](Context &ctx, NodeID id, const Value &) {
    return std::to_string(ctx.read(id).payload.at("value").integer() % 2);
  });
  engine.define("app", "1", {}, [](Context &ctx, NodeID id, const Value &p) {
    auto root = ctx.read(id);
    return p.string() + ctx.query("parity", root.dependencies.at(0).target);
  });
  engine.define("signature", "1", {}, [](Context &ctx, NodeID id, const Value &) {
    return ctx.facet(id, DependencyKind::Interface).at("interface").string();
  });
  engine.define("closure", "1", {}, [](Context &ctx, NodeID id, const Value &) {
    return ctx.resolved(id).hex();
  });
}
void build(Engine &e, std::string expected) {
  EXPECT_EQ(e.run("app", A, "result=").bytes, "result=" + expected);
  EXPECT_EQ(e.run("parity", C).bytes, "0");
  EXPECT_EQ(e.run("signature", B).bytes, "i64");
  EXPECT_FALSE(e.run("closure", A).bytes.empty());
}

TEST(Query, InspectionReportsFirstUnmatchedReadAndFindsHistoricalReverts) {
  Store store(":memory:");
  auto initial = setup(store);
  Engine cold(store, initial);
  define(cold);
  auto old = cold.run("app", A, "result=");
  auto leaf = cold.run("parity", B);
  EXPECT_THROW(cold.explain("app", A, "result="), Error);
  auto change = store.begin();
  change.put(constant(B, 2));
  Engine check(store, change.preview(), CacheMode::LookupOnly);
  define(check);
  auto absent = check.explain("app", A, "other=");
  EXPECT_FALSE(absent.record);
  EXPECT_NE(absent.identity, old.identity);
  auto stale = check.explain("app", A, "result=");
  EXPECT_EQ(stale.identity, old.identity);
  ASSERT_TRUE(stale.record);
  EXPECT_FALSE(stale.record->current());
  EXPECT_EQ(stale.record->inputs, old.inputs);
  EXPECT_EQ(stale.record->output, old.output);
  EXPECT_EQ(stale.record->matched, 1u);
  ASSERT_EQ(stale.record->trace.size(), 2u);
  EXPECT_EQ(stale.record->trace[1].array()[2].string(), "parity");
  EXPECT_FALSE(stale.record->worker);
  EXPECT_EQ(check.stats("app").executions, 0u);
  EXPECT_EQ(check.stats("parity").executions, 0u);
  for (int i = 2; i < 21; ++i) {
    change.put(constant(B, i));
    Engine child(store, change.preview());
    define(child);
    child.run("parity", B);
  }
  Engine revert(store, initial, CacheMode::LookupOnly);
  define(revert);
  for (int repeated = 0; repeated < 2; ++repeated) {
    auto match = revert.explain("parity", B);
    ASSERT_TRUE(match.record);
    EXPECT_TRUE(match.record->current());
    EXPECT_EQ(match.record->inputs, leaf.inputs);
    EXPECT_EQ(match.record->output, leaf.output);
    EXPECT_EQ(match.record->matched, 1u);
  }
  EXPECT_EQ(revert.stats("parity").executions, 0u);
  EXPECT_GE(revert.stats("parity").validations, 40u);
}

TEST(Query, SharedLeafFanoutMatchesFreshAcrossEdits) {
  for (int width : {32, 128, 512}) {
    TemporaryStore tmp;
    Store store(tmp.file);
    auto snapshot = setup(store);
    auto run = [width](Engine &engine) {
      define(engine);
      engine.define("fanout", "1", {}, [width](Context &ctx, NodeID id, const Value &) {
        std::string result;
        for (int i = 0; i < width; ++i)
          result += ctx.query("app", id, std::to_string(i));
        return result;
      });
      return engine.run("fanout", A, width).bytes;
    };
    {
      Engine cold(store, snapshot);
      run(cold);
      EXPECT_EQ(cold.stats("app").executions, width);
      EXPECT_EQ(cold.stats("parity").executions, 1u);
    }
    for (int value : {3, 5, 6, 8}) {
      auto tx = store.begin();
      tx.put(constant(B, value));
      auto next = tx.commit();
      Engine warm(store, next), fresh(store, next, CacheMode::Disabled);
      EXPECT_EQ(run(warm), run(fresh));
      EXPECT_EQ(warm.stats("parity").executions, 1u);
      EXPECT_EQ(warm.stats("app").executions, value == 6 ? width : 0);
      EXPECT_EQ(warm.stats("fanout").executions, value == 6 ? 1u : 0u);
    }
  }
}

TEST(Query, PersistentRedGreenAndUnrelatedReuse) {
  TemporaryStore tmp;
  {
    Store store(tmp.file);
    Engine cold(store, setup(store));
    define(cold);
    build(cold, "1");
    EXPECT_EQ(cold.stats("app").executions, 1u);
    EXPECT_EQ(cold.stats("parity").executions, 2u);
  }
  Store store(tmp.file);
  auto original = store.head();
  Engine warm(store, original);
  define(warm);
  build(warm, "1");
  for (const auto &[name, stats] : warm.statistics()) {
    EXPECT_EQ(stats.executions, 0u) << name;
    EXPECT_GT(stats.reused, 0u) << name;
  }
  auto tx = store.begin();
  tx.put(constant(B, 3));
  Engine sameOutput(store, tx.commit());
  define(sameOutput);
  build(sameOutput, "1");
  EXPECT_EQ(sameOutput.stats("parity").executedNodes, (std::vector{B}));
  EXPECT_EQ(sameOutput.stats("parity").unchangedOutputs, 1u);
  EXPECT_EQ(sameOutput.stats("app").executions, 0u);
  EXPECT_EQ(sameOutput.stats("closure").executions, 1u);
  EXPECT_EQ(sameOutput.stats("signature").executions, 0u);

  auto again = store.begin();
  again.put(constant(B, 4));
  Engine changed(store, again.commit());
  define(changed);
  build(changed, "0");
  EXPECT_EQ(changed.stats("parity").executedNodes, (std::vector{B}));
  EXPECT_EQ(changed.stats("app").changedOutputs, 1u);
  EXPECT_EQ(changed.stats("app").executions, 1u);
  EXPECT_EQ(changed.stats("signature").executions, 0u);

  Engine reverted(store, original);
  define(reverted);
  build(reverted, "1");
  for (const auto &[name, stats] : reverted.statistics())
    EXPECT_EQ(stats.executions, 0u) << name;
}

TEST(Query, ToolchainEnvironmentOptionsAndDisabledMode) {
  Store store(":memory:");
  auto snap = setup(store);
  Engine e1(store, snap);
  define(e1);
  auto baseline = e1.run("app", A, "x");
  EXPECT_EQ(e1.run("app", A, "x").output, baseline.output);
  EXPECT_EQ(e1.stats("app").memoryHits, 1u);
  EXPECT_EQ(e1.run("app", A, "y").bytes, "y1");
  EXPECT_EQ(e1.stats("app").executions, 2u);

  Engine e2(store, snap);
  define(e2, "2", "host-a");
  EXPECT_EQ(e2.run("app", A, "x").output, baseline.output);
  EXPECT_EQ(e2.stats("parity").executions, 1u);
  EXPECT_EQ(e2.stats("app").executions, 0u);
  Engine e3(store, snap);
  define(e3, "2", "host-b");
  e3.run("app", A, "x");
  EXPECT_EQ(e3.stats("parity").executions, 1u);
  Engine e4(store, snap);
  define(e4, "3", "host-b");
  e4.run("app", A, "x");
  EXPECT_EQ(e4.stats("parity").executions, 1u);

  Engine fresh(store, snap, CacheMode::Disabled);
  define(fresh);
  for (int i = 0; i < 2; ++i)
    EXPECT_EQ(fresh.run("app", A, "x").output, baseline.output);
  EXPECT_EQ(fresh.stats("parity").executions, 2u);
  EXPECT_EQ(fresh.stats("app").executions, 2u);
  EXPECT_EQ(fresh.stats("app").reused, 0u);
  EXPECT_EQ(fresh.stats("app").validations, 0u);
}

TEST(Query, DynamicReadsAndAbsenceAreTracked) {
  Store store(":memory:");
  auto evaluate = [&](Snapshot snapshot, std::string expected, int executions) {
    Engine engine(store, snapshot);
    engine.define("maybe", "1", {}, [](Context &ctx, NodeID id, const Value &) {
      if (!ctx.exists(id))
        return std::string("missing");
      auto selected = ctx.read(id).payload.at("value").integer() == 0 ? B : C;
      return std::to_string(ctx.read(selected).payload.at("value").integer());
    });
    EXPECT_EQ(engine.run("maybe", A).bytes, expected);
    EXPECT_EQ(engine.stats("maybe").executions, executions);
  };
  evaluate(store.head(), "missing", 1);
  auto tx = store.begin();
  tx.put(constant(A, 0));
  tx.put(constant(B, 5));
  tx.put(constant(C, 7));
  evaluate(tx.preview(), "5", 1);
  tx.put(constant(C, 8));
  evaluate(tx.preview(), "5", 0);
  tx.put(constant(A, 1));
  evaluate(tx.preview(), "8", 1);
  tx.erase(B);
  evaluate(tx.preview(), "8", 0);
  tx.erase(A);
  evaluate(tx.preview(), "missing", 0);
}

TEST(Query, ReadOnlyHistoricalMissIsCheckedOncePerTopLevelLookup) {
  constexpr int versions = 5, depth = 4;
  Store store(":memory:");
  auto program = [&](int v) {
    auto tx = store.begin();
    tx.put(constant(B, v));
    return tx.commit();
  };
  auto defineChain = [](Engine &engine) {
    engine.define("layer", "1", {}, [](Context &ctx, NodeID id, const Value &level) {
      if (auto n = level.integer())
        return ctx.query("layer", id, n - 1);
      return std::to_string(ctx.read(id).payload.at("value").integer());
    });
  };
  // Each layer has the same five historical output alternatives. None can
  // match the new input until the leaf and its consumers have run again.
  for (int i = 0; i < versions; ++i) {
    Engine writer(store, program(i));
    defineChain(writer);
    ASSERT_EQ(writer.run("layer", B, depth).bytes, std::to_string(i));
  }
  auto next = program(versions);
  Engine inspect(store, next, CacheMode::Inspect);
  Engine publish(store, next, CacheMode::LookupOnly);
  for (auto *reader : {&inspect, &publish}) {
    defineChain(*reader);
    auto stale = reader->explain("layer", B, depth);
    ASSERT_TRUE(stale.record);
    EXPECT_FALSE(stale.record->current());
    EXPECT_EQ(stale.record->matched, 0u);
    EXPECT_EQ(reader->stats("layer").validations, (depth + 1) * versions);
    EXPECT_EQ(reader->stats("layer").executions, 0u);
    EXPECT_EQ(reader->stats("layer").reused, 0u);
    EXPECT_THROW(reader->run("layer", B, depth), Error);
  }
  // Another engine can fill this key without changing the snapshot. Do
  // not let a previous inspection suppress either a hit or a signing check.
  Engine writer(store, next);
  defineChain(writer);
  auto current = writer.run("layer", B, depth);
  for (auto *reader : {&inspect, &publish}) {
    auto hit = reader->explain("layer", B, depth);
    ASSERT_TRUE(hit.record);
    EXPECT_TRUE(hit.record->current());
    EXPECT_EQ(hit.record->output, current.output);
    EXPECT_EQ(reader->run("layer", B, depth).bytes, current.bytes);
    EXPECT_EQ(reader->stats("layer").executions, 0u);
  }
}

TEST(Query, RecoveringFromAMissingReadOrFailedChildCannotHideDependencies) {
  Store store(":memory:");
  auto configure = [](Engine &engine) {
    define(engine);
    engine.define("recover", "1", {}, [](Context &ctx, NodeID id, const Value &child) {
      try {
        if (child.boolean())
          return ctx.query("parity", id);
        return std::to_string(ctx.read(id).payload.at("value").integer());
      } catch (const Error &) {
        return std::string("missing");
      }
    });
  };
  Engine initial(store, store.head());
  configure(initial);
  EXPECT_EQ(initial.run("recover", B, false).bytes, "missing");
  EXPECT_FALSE(initial.run("recover", B, true).reusable);
  Engine after(store, setup(store));
  configure(after);
  EXPECT_EQ(after.run("recover", B, false).bytes, "1");
  EXPECT_EQ(after.run("recover", B, true).bytes, "1");

  // A formerly successful child now throws. Validation must give the
  // parent a chance to take its exception-handling path.
  auto remove = store.begin();
  remove.erase(A);
  remove.erase(B);
  auto snapshot = remove.commit();
  Engine changed(store, snapshot), fresh(store, snapshot, CacheMode::Disabled);
  configure(changed);
  configure(fresh);
  auto fallback = changed.run("recover", B, true);
  EXPECT_EQ(fallback.bytes, "missing");
  EXPECT_EQ(fallback.output, fresh.run("recover", B, true).output);
  EXPECT_FALSE(fallback.reusable);
  EXPECT_EQ(changed.stats("parity").executions, 1u);
}

TEST(Query, FailedProbesAreConsumedOncePerCallAndNeverMemoized) {
  Store store(":memory:");
  int attempts = 0;
  auto configure = [&](Engine &engine) {
    engine.define("step", "1", {}, [&](Context &ctx, NodeID id, const Value &level) {
      if (level.integer() > 0)
        return ctx.query("step", id, level.integer() - 1);
      auto flags = ctx.read(id).payload.at("value").integer();
      if (flags == 1)
        return std::string("stable");
      ++attempts;
      if (flags == 3)
        throw std::logic_error("failed input");
      ctx.nonReusable();
      return std::to_string(attempts);
    });
    engine.define("pair", "1", {}, [](Context &ctx, NodeID id, const Value &) {
      try {
        auto first = ctx.query("step", id, 15);
        return first + ":" + ctx.query("step", id, 15);
      } catch (const std::logic_error &e) {
        return std::string(e.what());
      }
    });
  };
  Engine initial(store, setup(store));
  configure(initial);
  EXPECT_EQ(initial.run("pair", B).bytes, "stable:stable");
  auto edit = store.begin();
  edit.put(constant(B, 2));
  Engine unstable(store, edit.preview());
  configure(unstable);
  auto first = unstable.run("pair", B);
  EXPECT_FALSE(first.reusable);
  EXPECT_EQ(first.bytes, "1:2");
  EXPECT_EQ(unstable.stats("step").executions, 32u);
  EXPECT_EQ(unstable.run("pair", B).bytes, "3:4");
  edit.put(constant(B, 3));
  Engine failing(store, edit.preview());
  configure(failing);
  auto fallback = failing.run("pair", B);
  EXPECT_FALSE(fallback.reusable);
  EXPECT_EQ(fallback.bytes, "failed input");
  EXPECT_EQ(failing.stats("step").executions, 16u);
  EXPECT_EQ(attempts, 5);
}

TEST(Query, NeverPersistCyclesFailuresOrUncontrolledEffects) {
  Store store(":memory:");
  Engine e(store, store.head());
  int attempts = 0;
  e.define("volatile", "1", {}, [&](Context &ctx, NodeID, const Value &) {
    ctx.nonReusable();
    return std::to_string(++attempts);
  });
  e.define("parent", "1", {},
           [](Context &ctx, NodeID id, const Value &) { return ctx.query("volatile", id); });
  e.define("cycle", "1", {},
           [](Context &ctx, NodeID id, const Value &) { return ctx.query("cycle", id); });
  e.define("throw", "1", {}, [](Context &, NodeID, const Value &) -> std::string {
    throw Error("failure", "reject");
  });
  for (int i = 0; i < 2; ++i) {
    EXPECT_THROW(e.run("cycle", A), Error);
    EXPECT_THROW(e.run("throw", B), Error);
    EXPECT_FALSE(e.run("parent", A).reusable);
  }
  EXPECT_EQ(attempts, 2);
  EXPECT_EQ(e.stats("cycle").failures, 2u);
  EXPECT_EQ(e.stats("throw").failures, 2u);
  EXPECT_THROW(define(e), Error);
}

TEST(Query, RandomEditsAgreeWithFullRecomputation) {
  Store store(":memory:");
  setup(store);
  auto tx = store.begin();
  std::mt19937 rng(44);
  for (int i = 0; i < 100; ++i) {
    tx.put(constant(rng() % 2 ? B : C, int(rng() % 50)));
    auto snap = tx.preview();
    Engine inc(store, snap), fresh(store, snap, CacheMode::Disabled);
    define(inc);
    define(fresh);
    auto param = std::to_string(i % 4);
    EXPECT_EQ(inc.run("app", A, param).bytes, fresh.run("app", A, param).bytes);
    EXPECT_EQ(inc.run("closure", A).bytes, fresh.run("closure", A).bytes);
    EXPECT_EQ(inc.run("parity", C).bytes, fresh.run("parity", C).bytes);
  }
}

TEST(Query, ReplayReadsCheckedBindingPagesAndDefersUnusedRevisionBytes) {
  TemporaryStore tmp;
  auto defineSize = [](Engine &engine) {
    engine.define("size", "1", {}, [](Context &ctx, NodeID id, const Value &) {
      return ctx.exists(id) ? std::to_string(ctx.read(id).payload.at("data").string().size())
                            : "missing";
    });
  };
  auto data = Node(B, NodeKind::Constant, Object{{"data", std::string(1024 * 1024, 'x')}});
  {
    Store store(tmp.file);
    auto tx = store.begin();
    tx.put(data);
    Engine initial(store, tx.commit());
    defineSize(initial);
    EXPECT_EQ(initial.run("size", B).bytes, "1048576");
    auto change = store.begin();
    change.put(Node(B, NodeKind::Constant, Object{{"data", "new"}}));
    Engine updated(store, change.preview());
    defineSize(updated);
    EXPECT_EQ(updated.run("size", B).bytes, "3");
    change.erase(B);
    Engine erased(store, change.preview());
    defineSize(erased);
    EXPECT_EQ(erased.run("size", B).bytes, "missing");
  }
  // An unread payload can be damaged independently of the manifest.
  // Validate all non-dereferencing lookups, then force a real payload read.
  sqlite3 *raw = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &raw), SQLITE_OK);
  ASSERT_EQ(
      sqlite3_exec(raw, "UPDATE revisions SET payload=X'00'", nullptr, nullptr, nullptr),
      SQLITE_OK);
  ASSERT_EQ(sqlite3_changes(raw), 1);
  sqlite3_close(raw);
  Store store(tmp.file);
  auto view = store.head();
  EXPECT_EQ(view.revisionOf(B), data.revision);
  Engine warm(store, view);
  defineSize(warm);
  EXPECT_EQ(warm.run("size", B).bytes, "1048576");
  EXPECT_EQ(warm.stats("size").executions, 0u);
  EXPECT_THROW(view.at(B), Error);
  Engine fresh(store, view, CacheMode::Disabled);
  defineSize(fresh);
  EXPECT_THROW(fresh.run("size", B), Error);
  EXPECT_THROW(warm.run("size", B, "different"), Error);
}

TEST(Query, TraceReplayDefersBlobsUntilAnActualConsumerReadsThem) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto snap = setup(store);
  Engine initial(store, snap);
  define(initial);
  auto expected = initial.run("app", A, "app=");
  auto child = initial.run("parity", B);
  for (auto jobs : {1u, 4u}) {
    Engine warm(store, snap);
    define(warm);
    auto outcomes = warm.runMany(std::vector<QueryRequest>(8, {"app", A, "app="}), jobs);
    for (auto &entry : outcomes)
      EXPECT_EQ(entry.get().bytes, expected.bytes);
    EXPECT_EQ(warm.stats("parity").fingerprintHits, 1u);
    EXPECT_EQ(warm.stats("parity").blobReads, 0u);
    EXPECT_EQ(warm.stats("app").blobReads, 1u);
    // Both a new query body and direct API consumers need the real bytes.
    EXPECT_EQ(warm.run("app", A, "other=").bytes, "other=1");
    EXPECT_EQ(warm.run("parity", B).bytes, child.bytes);
    EXPECT_EQ(warm.stats("parity").blobReads, 1u);
    EXPECT_EQ(warm.stats("parity").executions, 0u);
  }
  sqlite3 *raw = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &raw), SQLITE_OK);
  auto sql = "UPDATE blobs SET data=X'00' WHERE hash='" + child.output.hex() + "'";
  ASSERT_EQ(sqlite3_exec(raw, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
  ASSERT_EQ(sqlite3_changes(raw), 1);
  sqlite3_close(raw);
  Engine warm(store, snap);
  define(warm);
  EXPECT_EQ(warm.run("app", A, "app=").bytes, expected.bytes);
  EXPECT_THROW(warm.run("parity", B), Error);
  EXPECT_THROW(warm.run("app", A, "compute="), Error);
  Engine observer(store, snap, CacheMode::Inspect);
  define(observer);
  auto description = observer.explain("app", A, "app=");
  ASSERT_TRUE(description.record);
  EXPECT_TRUE(description.record->current());
  EXPECT_EQ(observer.stats("app").blobReads, 0u);
  EXPECT_EQ(observer.stats("parity").blobReads, 0u);
  EXPECT_EQ(observer.run("app", A, "app=").bytes, expected.bytes);
  EXPECT_EQ(observer.stats("app").blobReads, 1u);
  EXPECT_EQ(observer.stats("parity").blobReads, 0u);
  EXPECT_THROW(observer.run("parity", B), Error);
  EXPECT_THROW(observer.run("app", A, "other-uncached="), Error);
  EXPECT_EQ(observer.stats("app").executions, 0u);
  EXPECT_EQ(observer.stats("parity").executions, 0u);
  Engine exporter(store, snap, CacheMode::LookupOnly);
  define(exporter);
  EXPECT_THROW(exporter.run("app", A, "app="), Error);
}

TEST(Query, ConcurrentFingerprintUpgradePreservesEmptyAndBinaryOutputs) {
  Store store(":memory:");
  auto snapshot = setup(store);
  auto prepare = [](Engine &engine) {
    engine.define("child", "1", {}, [](Context &, NodeID id, const Value &) {
      return id == B ? std::string{} : std::string("abc\0xyz", 7);
    });
    engine.define("parent", "1", {}, [](Context &ctx, NodeID id, const Value &) {
      return "value=" + ctx.query("child", id);
    });
  };
  Engine first(store, snapshot);
  prepare(first);
  for (auto id : {B, C})
    first.run("parent", id);
  Engine second(store, snapshot);
  prepare(second);
  for (auto id : {B, C})
    second.run("parent", id);
  EXPECT_EQ(second.stats("child").fingerprintHits, 2u);
  std::vector<QueryRequest> requests;
  for (int i = 0; i < 128; ++i)
    requests.push_back({"child", i % 2 ? B : C});
  auto replies = second.runMany(requests, 8);
  for (size_t i = 0; i < requests.size(); ++i)
    EXPECT_EQ(replies[i].get().bytes, first.run("child", requests[i].id).bytes);
  EXPECT_EQ(second.stats("child").executions, 0u);
}

TEST(Query, LargeBatchesRetainPendingBytesThenReloadDurablePayloadsWithoutExecuting) {
  Store store(":memory:");
  auto snapshot = setup(store);
  auto setupQueries = [](Engine &engine) {
    engine.define("large", "1", {}, [](Context &, NodeID, const Value &) {
      return std::string(1024 * 1024, 'x');
    });
    engine.define("read", "1", {}, [](Context &ctx, NodeID id, const Value &parameter) {
      auto first = ctx.query("large", id, parameter);
      auto second = ctx.query("large", id, parameter);
      if (first != second || first.size() != 1024 * 1024)
        throw Error("test", "incomplete child bytes");
      return std::to_string(first.size());
    });
  };
  std::vector<QueryRequest> requests;
  for (int i = 0; i < 38; ++i)
    requests.push_back({"read", B, i});
  {
    Engine engine(store, snapshot);
    setupQueries(engine);
    for (const auto &outcome : engine.runMany(requests, 4))
      EXPECT_EQ(outcome.get().bytes, "1048576");
    for (const auto &request : requests)
      EXPECT_EQ(engine.run("large", B, request.parameters).bytes.size(), 1024u * 1024u);
    EXPECT_EQ(engine.stats("large").executions, requests.size());
    EXPECT_GT(engine.stats("large").blobReads, 0u);
  }
  // The lookup-only exchange checks all payloads and still bounds the
  // retained bytes. Later requests may reload the excess.
  Engine exporter(store, snapshot, CacheMode::LookupOnly);
  setupQueries(exporter);
  for (const auto &outcome : exporter.runMany(requests, 2))
    EXPECT_EQ(outcome.get().bytes, "1048576");
  auto reads = exporter.stats("large").blobReads;
  EXPECT_EQ(reads, requests.size());
  for (const auto &request : requests)
    EXPECT_EQ(exporter.run("large", B, request.parameters).bytes.size(), 1024u * 1024u);
  EXPECT_GT(exporter.stats("large").blobReads, reads);
  EXPECT_EQ(exporter.stats("large").executions, 0u);
}

TEST(Query, EarlierFullGroupSurvivesALaterFlushFailure) {
  TemporaryStore tmp;
  Store store(tmp.file);
  Engine engine(store, setup(store));
  engine.define("item", "1", {}, [](Context &, NodeID, const Value &v) {
    return std::to_string(v.integer());
  });
  sqlite3 *raw = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &raw), SQLITE_OK);
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
  ASSERT_EQ(
      sqlite3_exec(raw,
                   "CREATE TRIGGER injection AFTER INSERT ON query_results WHEN NEW.seq=4099 "
                   "BEGIN SELECT RAISE(ABORT,'second flush'); END",
                   nullptr, nullptr, nullptr),
      SQLITE_OK);
  std::vector<QueryRequest> requests;
  for (int i = 0; i < 4100; ++i)
    requests.push_back({"item", A, i});
  EXPECT_THROW(engine.runMany(requests, 4), Error);
  ASSERT_EQ(sqlite3_exec(raw, "DROP TRIGGER injection", nullptr, nullptr, nullptr),
            SQLITE_OK);
  auto retry = engine.runMany(requests, 4);
  for (size_t i = 0; i < retry.size(); ++i)
    EXPECT_EQ(retry[i].get().bytes, std::to_string(i));
  EXPECT_EQ(engine.stats("item").executions, 4104u);
  EXPECT_EQ(engine.stats("item").reused, 4096u);
  EXPECT_EQ(engine.stats("item").memoryHits, 0u);
}

TEST(Query, CorruptionFailsClosed) {
  TemporaryStore temp;
  Store store(temp.file);
  Engine first(store, setup(store));
  define(first);
  first.run("parity", B);
  sqlite3 *db = nullptr;
  ASSERT_EQ(sqlite3_open(temp.file.c_str(), &db), SQLITE_OK);
  ASSERT_EQ(
      sqlite3_exec(db, "UPDATE query_results SET trace = X'00'", nullptr, nullptr, nullptr),
      SQLITE_OK);
  sqlite3_close(db);
  Engine warm(store, store.head());
  define(warm);
  EXPECT_THROW(warm.run("parity", B), Error);
}

TEST(Query, FailedBatchRollsBackAndDiscardsTentativeMemoEntries) {
  for (unsigned jobs : {1u, 4u}) {
    TemporaryStore temp;
    Store store(temp.file);
    auto snapshot = setup(store);
    Engine engine(store, snapshot);
    auto configure = [](Engine &e) {
      e.define("param", "1", {}, [](Context &ctx, NodeID id, const Value &param) {
        return encode(Array{ctx.read(id).payload, param});
      });
    };
    configure(engine);
    std::vector<QueryRequest> tasks;
    for (int i = 0; i < 32; ++i)
      tasks.push_back({"param", B, i});
    auto sql = [&](const char *statement) {
      sqlite3 *raw = nullptr;
      ASSERT_EQ(sqlite3_open(temp.file.c_str(), &raw), SQLITE_OK);
      std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
      ASSERT_EQ(sqlite3_exec(raw, statement, nullptr, nullptr, nullptr), SQLITE_OK);
    };
    sql("CREATE TRIGGER injection BEFORE INSERT ON query_results "
        "WHEN (SELECT count(*) FROM query_results)=2 "
        "BEGIN SELECT RAISE(ABORT,'write failure'); END");
    EXPECT_THROW(engine.runMany(tasks, jobs), Error);
    sql("DROP TRIGGER injection");
    auto retried = engine.runMany(tasks, jobs);
    EXPECT_EQ(engine.stats("param").executions, 64u);
    EXPECT_EQ(engine.stats("param").memoryHits, 0u);
    Engine reopened(store, snapshot, CacheMode::LookupOnly);
    configure(reopened);
    auto reused = reopened.runMany(tasks, jobs);
    for (size_t i = 0; i < tasks.size(); ++i)
      EXPECT_EQ(retried[i].get().output, reused[i].get().output);
    EXPECT_EQ(reopened.stats("param").reused, 32u);
  }
}
} // namespace
} // namespace graphc::test
