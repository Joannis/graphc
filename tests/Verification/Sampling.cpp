#include "../TestStore.h"
#include "graphc/Verification/Verification.h"
#include <algorithm>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const NodeID subject = NodeID::named("sample.unit"), property = NodeID::named("property"),
             safety = NodeID::named("safety");
const Signature unary{{Type::I64}, Type::I64};
const Value x = Array{"arg", 0}, y = Array{"arg", 1}, result = Array{"result"};
const Value increment = Array{"add", x, 1};
const Value correct = Array{"eq", result, increment};

Report run(Engine &engine, Policy policy = Policy::Default) {
  registerVerification(engine, Target::native(2), Runner{GRAPHC_RUNNER});
  return verify(engine, policy, 4);
}

const Evidence &get(const Report &report, NodeID id) {
  auto it = std::ranges::find(report.evidence, id, &Evidence::obligation);
  if (it == report.evidence.end())
    throw Error("test", "expected evidence missing");
  return *it;
}

TEST(Sampling, SeedAndImplementationChangesInvalidateOnlyAffectedEmpiricalEvidence) {
  TemporaryStore tmp;
  auto initial = [&] {
    Store store(tmp.file);
    auto tx = store.begin();
    tx.put(makeFunction(subject, unary, increment));
    tx.put(makePropertyTest(property, subject, 42, 256, correct));
    tx.put(makeFuzzTest(safety, subject, -1, 16));
    Engine e(store, tx.commit());
    auto report = run(e);
    EXPECT_TRUE(report.ok());
    EXPECT_EQ(get(report, property).status, Status::Passed);
    EXPECT_EQ(get(report, safety).status, Status::Passed);
    EXPECT_EQ(e.stats("compile").executions, 1u);
    EXPECT_EQ(e.events("test_case"), 272u);
    EXPECT_EQ(e.events("jit_link"), 2u);
    EXPECT_EQ(e.events("solver_check"), 0u);
    return report;
  }();
  Store store(tmp.file);
  Engine warm(store, store.head());
  auto reused = run(warm);
  ASSERT_TRUE(reused.ok());
  EXPECT_EQ(statistics(warm).at("query_executions").integer(), 0);
  EXPECT_EQ(warm.events("test_case"), 0u);
  EXPECT_EQ(get(reused, property).value(), get(initial, property).value());
  EXPECT_FALSE(verify(warm, Policy::Tested).ok());
  EXPECT_FALSE(verify(warm, Policy::Critical).ok());
  auto edit = store.begin();
  edit.put(makePropertyTest(property, subject, 43, 256, correct));
  EXPECT_THROW(authorize(edit.base(), edit.preview(), Access::Implementation), Error);
  Engine changed(store, edit.commit());
  auto current = run(changed);
  ASSERT_TRUE(current.ok());
  EXPECT_EQ(changed.stats("run_test").executedNodes, std::vector{property});
  EXPECT_EQ(changed.stats("compile").executions, 0u);
  EXPECT_EQ(changed.events("test_case"), 256u);
  EXPECT_NE(get(initial, property).key, get(current, property).key);
  EXPECT_NE(get(initial, property).details.at("inputs"),
            get(current, property).details.at("inputs"));
  EXPECT_EQ(get(initial, safety).value(), get(current, safety).value());
  Engine fresh(store, store.head(), CacheMode::Disabled);
  auto recomputed = run(fresh);
  for (auto id : {property, safety})
    EXPECT_EQ(get(current, id).value(), get(recomputed, id).value());

  auto changeFunction = store.begin();
  changeFunction.put(makeFunction(subject, unary, x));
  Engine broken(store, changeFunction.commit());
  auto failures = run(broken);
  EXPECT_FALSE(failures.ok());
  EXPECT_EQ(broken.stats("run_test").executions, 2u);
  EXPECT_EQ(get(failures, safety).status, Status::Passed);
  EXPECT_EQ(get(failures, property).status, Status::Failed);
  auto &example = get(failures, property).details.at("counterexample");
  EXPECT_EQ(example.at("case").integer(), 0);
  EXPECT_EQ(example.at("args"), Value(Array{0}));
  EXPECT_EQ(example.at("actual").integer(), 0);
}

TEST(Sampling, ReportsGuardOriginAndAReproducibleInput) {
  Store store(":memory:");
  auto tx = store.begin();
  auto divide = NodeID::named("unsafe.div");
  Signature sig{{Type::I64, Type::I64}, Type::I64};
  tx.put(makeFunction(divide, sig, Array{"div", x, y}));
  tx.put(makeFunction(subject, sig, Array{"call", divide.str(), x, y}));
  tx.put(makeFuzzTest(safety, subject, 11, 64));
  Engine engine(store, tx.commit());
  auto report = run(engine);
  ASSERT_FALSE(report.ok());
  auto &entry = get(report, safety);
  EXPECT_EQ(entry.status, Status::Failed);
  EXPECT_TRUE(entry.reusable);
  EXPECT_EQ(entry.details.at("diagnostic").at("node").string(), divide.str());
  auto &example = entry.details.at("counterexample");
  EXPECT_EQ(example.at("reason").string(), "division");
  EXPECT_EQ(example.at("case").integer(), 1);
  EXPECT_EQ(example.at("args"), Value(Array{1, 0}));
  EXPECT_EQ(engine.events("test_case"), 2u);
  Engine again(store, store.head());
  auto cached = run(again);
  EXPECT_FALSE(cached.ok());
  EXPECT_EQ(get(cached, safety).value(), entry.value());
  EXPECT_EQ(again.events("jit_link"), 0u);
}

TEST(Sampling, PredicateSemanticsRespectLazyBranchesStrictBooleansAndSignedBounds) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(subject, {{Type::I64, Type::Bool}, Type::Bool},
                      Array{"if", y, Array{"lt", x, 0}, Array{"ge", x, 0}}));
  auto expected = Array{"eq", result, Array{"eq", y, Array{"lt", x, 0}}};
  auto bad = Array{"eq", Array{"rem", x, -1}, 0};
  auto guarded = Array{"if", Array{"eq", x, INT64_MIN}, true, bad};
  tx.put(
      makePropertyTest(property, subject, INT64_MIN, 256, Array{"and", expected, guarded}));
  Engine valid(store, tx.preview());
  ASSERT_TRUE(run(valid).ok());
  tx.put(makePropertyTest(property, subject, 0, 5, Array{"or", true, bad}));
  Engine invalid(store, tx.preview());
  auto report = run(invalid);
  ASSERT_FALSE(report.ok());
  auto &example = get(report, property).details.at("counterexample");
  EXPECT_EQ(example.at("reason").string(), "predicate_division");
  EXPECT_EQ(example.at("args").array().front().integer(), INT64_MIN);
  EXPECT_EQ(invalid.stats("compile").executions, 0u);
}

TEST(Sampling, MalformedTestsFailClosed) {
  EXPECT_THROW(makeFuzzTest(safety, subject, 0, 0), Error);
  EXPECT_THROW(makePropertyTest(property, subject, 0, 257, true), Error);
  EXPECT_THROW(testNode(safety, Object{{"subject", subject.str()},
                                       {"suite", "fuzz"},
                                       {"cases", 4},
                                       {"status", "passed"}}),
               Error);
  EXPECT_THROW(testNode(safety, Object{{"subject", subject.str()},
                                       {"suite", "fuzz"},
                                       {"cases", 4},
                                       {"seed", 3},
                                       {"expected", 0}}),
               Error);
  for (auto predicate :
       {x, Value(Array{"call", subject.str(), x}), Value(Array{"eq", y, 0})}) {
    auto node = makePropertyTest(property, subject, 0, 4, predicate);
    EXPECT_THROW(checkTest(property, node.payload, unary), Error);
  }
}
} // namespace
} // namespace graphc::test
