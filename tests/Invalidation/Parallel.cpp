#include "../../lib/Query/Cache.h"
#include "../TestStore.h"
#include "graphc/Verification/Verification.h"
#include <atomic>
#include <barrier>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const auto left = NodeID::named("left"), right = NodeID::named("right"),
           shared = NodeID::named("shared");

TEST(Parallel, DedicatedReadersAreReadOnlyAndObserveNewDurableBlobs) {
  TemporaryStore tmp;
  Store store(tmp.file);
  // Open the reader before the first graph operation on a brand new WAL.
  auto reader = Cache(store).reader();
  ASSERT_NE(reader, nullptr);
  auto first = store.putBlob("one");
  EXPECT_EQ(reader->blob(first), "one");
  EXPECT_THROW(reader->putBlob("forbidden"), Error);
  EXPECT_THROW(store.blob(hash("blob", "forbidden")), Error);
  auto second = store.putBlob("two");
  EXPECT_EQ(reader->blob(second), "two");
  Store memory(":memory:");
  EXPECT_EQ(Cache(memory).reader(), nullptr);
}

TEST(Parallel, FileReadersFollowTheSelectedGraphAcrossAnIndependentBranchUpdate) {
  TemporaryStore tmp;
  Store store(tmp.file);
  Store writer(tmp.file);
  auto constant = [](NodeID id, int value) {
    return Node(id, NodeKind::Constant, Object{{"value", value}});
  };
  auto tx = store.begin();
  tx.put(constant(left, 1));
  tx.put(constant(right, 2));
  auto before = tx.commit();
  std::once_flag edit;
  std::vector<QueryRequest> tasks;
  for (int i = 0; i < 1024; ++i)
    tasks.push_back({"select", i % 2 ? left : right, i});
  auto check = [&](const Snapshot &snapshot, CacheMode mode, int expected, size_t runs,
                   unsigned jobs, size_t readers) {
    Engine engine(store, snapshot, mode);
    engine.define("select", "1", {}, [&](Context &ctx, NodeID id, const Value &param) {
      std::call_once(edit, [&] {
        auto change = writer.begin();
        change.put(constant(left, 3));
        change.commit();
      });
      auto value = ctx.read(id).payload.at("value").integer();
      return std::to_string(param.integer()) + "/" + std::to_string(value);
    });
    auto outcomes = engine.runMany(tasks, jobs);
    for (size_t i = 0; i < outcomes.size(); ++i)
      ASSERT_EQ(outcomes[i].get().bytes,
                std::to_string(i) + "/" + std::to_string(i % 2 ? expected : 2));
    EXPECT_EQ(engine.events("cache_reader"), readers);
    EXPECT_EQ(engine.stats("select").executions, runs);
    EXPECT_EQ(engine.stats("select").reused, tasks.size() - runs);
  };
  check(before, CacheMode::Persistent, 1, 1024, 4, 4);
  auto after = store.head();
  ASSERT_NE(before.id(), after.id());
  check(before, CacheMode::LookupOnly, 1, 0, 4, 4);
  check(after, CacheMode::Persistent, 3, 512, 4, 4);
  check(after, CacheMode::Disabled, 3, 1024, 4, 0);
  check(before, CacheMode::Persistent, 1, 0, 4, 4);
  check(after, CacheMode::Persistent, 3, 0, 1, 0);
}

TEST(Parallel, SharesNestedQueriesAndPreservesResultsInRequestOrder) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(Node(shared, NodeKind::Constant, Object{{"value", 42}}));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  std::barrier both(2);
  std::atomic<int> executions{0};
  engine.define("shared", "1", {}, [&](Context &ctx, NodeID id, const Value &) {
    ++executions;
    ctx.event("observed");
    return ctx.resolved(id).hex();
  });
  engine.define("root", "1", {}, [&](Context &ctx, NodeID id, const Value &) {
    both.arrive_and_wait();
    return id.str() + ctx.query("shared", shared);
  });
  std::vector<QueryRequest> tasks{
      {"root", right}, {"root", left}, {"absent", left}, {"root", right}, {"shared", shared}};
  auto results = engine.runMany(tasks, 2);
  auto digest = snapshot.resolved().at(shared).hex();
  ASSERT_EQ(results.size(), tasks.size());
  EXPECT_EQ(results[0].get().bytes, right.str() + digest);
  EXPECT_EQ(results[1].get().bytes, left.str() + digest);
  EXPECT_THROW(results[2].get(), Error);
  EXPECT_EQ(results[3].get().bytes, results[0].get().bytes);
  EXPECT_EQ(results[4].get().bytes, digest);
  EXPECT_EQ(executions, 1);
  EXPECT_EQ(engine.events("observed"), 1u);
  EXPECT_EQ(engine.stats("root").executions, 2u);
  EXPECT_EQ(engine.stats("shared").memoryHits, 2u);
  EXPECT_EQ(engine.run("root", left).bytes, left.str() + digest);
  EXPECT_EQ(engine.stats("root").memoryHits, 2u);
  EXPECT_THROW(engine.runMany(tasks, 0), Error);
  EXPECT_THROW(engine.runMany(tasks, Engine::MaxJobs + 1), Error);
}

TEST(Parallel, CrossWorkerCycleFailsInsteadOfDeadlocking) {
  Store store(":memory:");
  Engine engine(store, store.head());
  std::barrier both(2);
  std::atomic<int> entries{0};
  engine.define("cycle", "1", {}, [&](Context &ctx, NodeID id, const Value &) {
    if (entries.fetch_add(1) < 2)
      both.arrive_and_wait();
    return ctx.query("cycle", id == left ? right : left);
  });
  std::vector<QueryRequest> tasks{{"cycle", left}, {"cycle", right}};
  auto results = engine.runMany(tasks, 2);
  for (const auto &result : results) {
    try {
      result.get();
      FAIL();
    } catch (const Error &e) {
      EXPECT_EQ(e.code, "query_cycle");
    }
  }
  EXPECT_GE(engine.stats("cycle").failures, 2u);
}

TEST(Parallel, NonReusableAndDisabledRequestsAlwaysExecute) {
  Store store(":memory:");
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, store.head(), mode);
    std::atomic<int> executions{0};
    engine.define("counter", "1", {}, [&](Context &ctx, NodeID, const Value &) {
      if (mode == CacheMode::Persistent)
        ctx.nonReusable();
      ++executions;
      return std::string("value");
    });
    std::vector<QueryRequest> tasks(32, {"counter", shared});
    for (auto &result : engine.runMany(tasks, 8))
      EXPECT_EQ(result.get().bytes, "value");
    EXPECT_EQ(executions, 32);
    EXPECT_EQ(engine.stats("counter").executions, 32u);
  }
}

TEST(Parallel, DeepContractChainAgreesAcrossWorkersAndCacheModes) {
  Store store(":memory:");
  auto tx = store.begin();
  auto function = [](int i) { return NodeID::named("fn" + std::to_string(i)); };
  auto contract = [](int i) { return NodeID::named("contract" + std::to_string(i)); };
  auto proof = NodeID::named("proof");
  for (int i = 0; i <= MaxCallDepth; ++i) {
    bool leaf = i == MaxCallDepth;
    Value value = leaf ? Value(1) : Value(Array{"call", function(i + 1).str()});
    tx.put(makeFunction(function(i), {{}, Type::I64}, value));
    std::vector<NodeID> assumptions;
    if (!leaf)
      assumptions.push_back(contract(i + 1));
    tx.put(makeContract(contract(i), function(i), true, Array{"eq", Array{"result"}, 1},
                        assumptions));
  }
  tx.put(makeProof(proof, contract(1)));
  auto snapshot = tx.commit();
  // Force a single worker to traverse the whole chain before any other
  // worker can memoize a subchain. Exercise both execution and trace replay.
  std::vector<QueryRequest> requests{{"verify_proof", proof}, {"type_check", function(0)}};
  auto check = [&](CacheMode mode, unsigned jobs) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(), Runner{GRAPHC_RUNNER});
    auto outcomes = engine.runMany(requests, jobs);
    const auto &result = outcomes.front().get();
    auto guarantee = decode(result.bytes);
    EXPECT_EQ(guarantee.at("status").string(), "proven");
    EXPECT_EQ(guarantee.at("details").at("depth_bound").integer(), MaxCallDepth);
    EXPECT_EQ(engine.events("solver_check"),
              mode == CacheMode::LookupOnly ? 0u : static_cast<unsigned>(MaxCallDepth));
    return result.output;
  };
  auto cold = check(CacheMode::Persistent, 2);
  EXPECT_EQ(check(CacheMode::LookupOnly, 2), cold);
  EXPECT_EQ(check(CacheMode::Disabled, 1), cold);
  Engine beyond(store, snapshot);
  registerVerification(beyond, Target::native(), Runner{GRAPHC_RUNNER});
  auto rejected = beyond.run("verify_contract", contract(0));
  EXPECT_EQ(decode(rejected.bytes).at("status").string(), "unsupported");
  EXPECT_FALSE(rejected.reusable);
  EXPECT_EQ(beyond.events("solver_check"), 0u);

  auto cycle = store.begin();
  cycle.put(makeFunction(function(MaxCallDepth), {{}, Type::I64},
                         Array{"call", function(1).str()}));
  cycle.put(makeContract(contract(MaxCallDepth), function(MaxCallDepth), true, true,
                         {contract(1)}));
  Engine recursive(store, cycle.preview());
  registerVerification(recursive, Target::native(), Runner{GRAPHC_RUNNER});
  auto result = recursive.runMany(requests, 2).front().get();
  EXPECT_EQ(decode(result.bytes).at("status").string(), "unsupported");
  EXPECT_FALSE(result.reusable);
  EXPECT_EQ(recursive.events("solver_check"), 0u);
}

TEST(Parallel, CompilerTestsAndProofsShareWorkAndAgreeWithFreshExecution) {
  Store store(":memory:");
  auto tx = store.begin();
  const Signature sig{{Type::I64}, Type::I64};
  Value x = Array{"arg", 0};
  auto sharedContract = NodeID::named("sharedContract");
  tx.put(makeFunction(shared, sig, Array{"add", x, 1}));
  tx.put(makeContract(sharedContract, shared, true,
                      Array{"eq", Array{"result"}, Array{"add", x, 1}}));
  for (int i = 0; i < 8; ++i) {
    auto key = std::to_string(i);
    auto fn = NodeID::named("callee" + key);
    tx.put(makeFunction(fn, sig, Array{"mul", Array{"call", shared.str(), x}, i}));
    tx.put(makeTest(NodeID::named("test" + key), fn, {7}, 8 * i));
    tx.put(makeContract(NodeID::named("contract" + key), fn, true,
                        Array{"eq", Array{"result"}, Array{"mul", Array{"add", x, 1}, i}},
                        {sharedContract}));
  }
  auto graph = tx.commit();
  auto run = [](Engine &engine, unsigned jobs) {
    registerVerification(engine, Target::native(), Runner{GRAPHC_RUNNER});
    return verify(engine, Policy::Critical, jobs);
  };
  Engine cold(store, graph);
  auto parallel = run(cold, 4);
  ASSERT_TRUE(parallel.ok());
  EXPECT_EQ(cold.stats("type_check").executions, 9u);
  EXPECT_EQ(cold.stats("compile").executions, 9u);
  EXPECT_EQ(cold.stats("verify_contract").executions, 9u);
  EXPECT_EQ(cold.events("solver_check"), 9u);
  EXPECT_EQ(cold.events("jit_link"), 8u);
  Engine warm(store, graph);
  auto reused = run(warm, 8);
  EXPECT_TRUE(reused.ok());
  for (auto &[name, stats] : warm.statistics())
    EXPECT_EQ(stats.executions, 0u) << name;
  Engine fresh(store, graph, CacheMode::Disabled);
  auto independent = run(fresh, 1);
  ASSERT_TRUE(independent.ok());
  ASSERT_EQ(independent.evidence.size(), parallel.evidence.size());
  ASSERT_EQ(reused.evidence.size(), parallel.evidence.size());
  for (size_t i = 0; i < parallel.evidence.size(); ++i) {
    auto expected = independent.evidence[i].value();
    EXPECT_EQ(parallel.evidence[i].value(), expected);
    EXPECT_EQ(reused.evidence[i].value(), expected);
  }
}
} // namespace
} // namespace graphc::test
