#include "../TestStore.h"
#include "graphc/Verification/Verification.h"
#include <algorithm>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto application = NodeID::named("Application"),
           navigation = NodeID::named("Navigation"), distance = NodeID::named("Distance"),
           motor = NodeID::named("Motor"), telemetry = NodeID::named("Telemetry"),
           serialization = NodeID::named("Serialization");
const Signature unary{{Type::I64}, Type::I64};
const Value x = Array{"arg", 0};

NodeID testFor(NodeID id) { return NodeID::named("unit." + id.str()); }
Value call(NodeID id) { return Array{"call", id.str(), x}; }
Snapshot program(Store &store) {
  auto tx = store.begin();
  auto add = [&](NodeID id, Value body, int expected) {
    tx.put(makeFunction(id, unary, std::move(body)));
    tx.put(makeTest(testFor(id), id, {3}, expected));
  };
  add(distance, Array{"add", x, 1}, 4);
  add(motor, Array{"mul", x, 2}, 6);
  add(navigation, Array{"add", call(distance), call(motor)}, 10);
  add(serialization, Array{"sub", x, 1}, 2);
  add(telemetry, call(serialization), 2);
  add(application, Array{"add", call(navigation), call(telemetry)}, 12);
  return tx.commit();
}

Report check(Engine &engine) {
  registerVerification(engine, Target::native(), runner);
  return verify(engine, Policy::Tested);
}

TEST(Verification, WarmBuildAndDistanceEdit) {
  TemporaryStore tmp;
  {
    Store store(tmp.file);
    Engine cold(store, program(store));
    auto report = check(cold);
    EXPECT_TRUE(report.ok());
    EXPECT_EQ(report.checked, 6u);
    EXPECT_EQ(report.evidence.size(), 6u);
    EXPECT_EQ(cold.stats("run_test").executions, 6u);
    EXPECT_EQ(cold.stats("compile").executions, 6u);
    EXPECT_EQ(cold.events("jit_link"), 6u);
  }
  Store store(tmp.file);
  Engine warm(store, store.head());
  EXPECT_TRUE(check(warm).ok());
  for (const auto &[name, s] : warm.statistics())
    EXPECT_EQ(s.executions, 0u) << name;
  EXPECT_EQ(warm.events("jit_link"), 0u);

  auto tx = store.begin();
  tx.put(makeFunction(distance, unary, Array{"if", Array{"eq", x, 3}, 4, x}));
  EXPECT_NO_THROW(authorize(tx.base(), tx.preview(), Access::Implementation));
  Engine changed(store, tx.commit());
  auto report = check(changed);
  EXPECT_TRUE(report.ok());
  auto expected = std::vector{testFor(distance), testFor(navigation), testFor(application)};
  std::sort(expected.begin(), expected.end());
  EXPECT_EQ(changed.stats("run_test").executedNodes, expected);
  EXPECT_EQ(changed.stats("compile").executedNodes, (std::vector{distance}));
  EXPECT_EQ(changed.stats("type_check").executedNodes, (std::vector{distance}));
  EXPECT_EQ(changed.events("jit_link"), 3u);
  Engine fresh(store, store.head(), CacheMode::Disabled);
  auto recomputed = check(fresh);
  ASSERT_EQ(recomputed.evidence.size(), report.evidence.size());
  for (size_t i = 0; i < report.evidence.size(); ++i)
    EXPECT_EQ(report.evidence[i].value(), recomputed.evidence[i].value());
}

TEST(Verification, TestOnlyChangeDoesNotCompileAndCannotBeHidden) {
  Store store(":memory:");
  auto tx = store.begin();
  auto test = testFor(distance);
  tx.put(makeFunction(distance, unary, Array{"add", x, 1}));
  tx.put(makeTest(test, distance, {3}, 4));
  Engine cold(store, tx.commit());
  auto baseline = check(cold);
  ASSERT_TRUE(baseline.ok());
  auto edit = store.begin();
  edit.put(makeTest(test, distance, {4}, 8));
  EXPECT_THROW(authorize(edit.base(), edit.preview(), Access::Implementation), Error);
  EXPECT_NO_THROW(authorize(edit.base(), edit.preview(), Access::Specification));
  Engine modified(store, edit.commit());
  auto report = check(modified);
  EXPECT_FALSE(report.ok());
  ASSERT_EQ(report.evidence.size(), 1u);
  auto &failed = report.evidence.front();
  EXPECT_EQ(failed.status, Status::Failed);
  EXPECT_EQ(failed.details.at("actual").integer(), 5);
  EXPECT_NE(failed.key, baseline.evidence.front().key);
  EXPECT_EQ(modified.stats("compile").executions, 0u);
  EXPECT_EQ(modified.stats("run_test").executions, 1u);
  Engine persisted(store, store.head());
  EXPECT_FALSE(check(persisted).ok());
  EXPECT_EQ(persisted.stats("run_test").executions, 0u);

  auto remove = store.begin();
  remove.erase(test);
  EXPECT_THROW(authorize(remove.base(), remove.preview(), Access::Implementation), Error);
  Engine missing(store, remove.preview());
  EXPECT_FALSE(check(missing).ok());
  EXPECT_THROW(policy("ignore_failures"), Error);
  auto fix = store.begin();
  fix.put(makeFunction(distance, unary, Array{"mul", x, 2}));
  EXPECT_NO_THROW(authorize(fix.base(), fix.preview(), Access::Implementation));
  Engine fixed(store, fix.preview());
  EXPECT_TRUE(check(fixed).ok());
}

TEST(Verification, EnvironmentAndWorkerFailuresCannotReusePasses) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(distance, unary, x));
  tx.put(makeTest(testFor(distance), distance, {1}, 1));
  auto snapshot = tx.commit();
  Engine initial(store, snapshot);
  EXPECT_TRUE(check(initial).ok());
  auto runtime = runner;
  runtime.timeout = std::chrono::milliseconds{4000};
  runtime.binary = "/nonexistent/graphc/runner";
  for (int i = 0; i < 2; ++i) {
    Engine engine(store, snapshot);
    registerVerification(engine, Target::native(), runtime);
    auto report = verify(engine);
    EXPECT_FALSE(report.ok());
    ASSERT_EQ(report.evidence.size(), 1u);
    EXPECT_EQ(report.evidence[0].status, Status::Unknown);
    EXPECT_FALSE(report.evidence[0].reusable);
    EXPECT_EQ(engine.stats("run_test").executions, 1u);
  }
  Engine differentTarget(store, snapshot);
  registerVerification(differentTarget, Target::native(2), runner);
  EXPECT_TRUE(verify(differentTarget).ok());
  EXPECT_EQ(differentTarget.stats("run_test").executions, 1u);
}

TEST(Verification, TimeoutsAreInconclusiveAndNeverReused) {
  Store store(":memory:");
  auto tx = store.begin();
  auto recursive = Array{"call", distance.str(), Array{"sub", x, 1}};
  tx.put(makeFunction(distance, unary,
                      Array{"if", Array{"lt", x, 1}, 1, Array{"add", recursive, recursive}}));
  tx.put(makeTest(testFor(distance), distance, {55}, 0));
  auto snapshot = tx.commit();
  auto limited = runner;
  limited.timeout = std::chrono::milliseconds{150};
  for (int i = 0; i < 2; ++i) {
    Engine engine(store, snapshot);
    registerVerification(engine, Target::native(), limited);
    auto report = verify(engine);
    ASSERT_FALSE(report.ok());
    ASSERT_EQ(report.evidence.size(), 1u);
    EXPECT_EQ(report.evidence[0].status, Status::Timeout);
    EXPECT_FALSE(report.evidence[0].reusable);
    EXPECT_EQ(engine.stats("run_test").executions, 1u);
  }
}

TEST(Verification, TimedOutTemplateIsRetiredBeforeFollowingTest) {
  Store store(":memory:");
  auto tx = store.begin();
  auto recursive = Array{"call", distance.str(), Array{"sub", x, 1}};
  tx.put(makeFunction(distance, unary,
                      Array{"if", Array{"lt", x, 1}, 1, Array{"add", recursive, recursive}}));
  auto before = NodeID::parse("98000000-0000-4000-8000-000000000001");
  auto slow = NodeID::parse("98000000-0000-4000-8000-000000000002");
  auto after = NodeID::parse("98000000-0000-4000-8000-000000000003");
  tx.put(makeTest(before, distance, {3}, 8));
  tx.put(makeTest(slow, distance, {55}, 0));
  tx.put(makeTest(after, distance, {4}, 16));
  auto snapshot = tx.commit();
  auto limited = runner;
  limited.timeout = std::chrono::milliseconds{150};
  Engine cold(store, snapshot);
  registerVerification(cold, Target::native(), limited);
  auto report = verify(cold, Policy::Tested, 1);
  ASSERT_EQ(report.evidence.size(), 3u);
  EXPECT_EQ(report.evidence[0].status, Status::Passed);
  EXPECT_EQ(report.evidence[1].status, Status::Timeout);
  EXPECT_EQ(report.evidence[2].status, Status::Passed);
  EXPECT_FALSE(report.evidence[1].reusable);
  EXPECT_EQ(cold.events("jit_link"), 2u);
  EXPECT_EQ(cold.events("test_template_hits"), 1u);
  EXPECT_EQ(cold.events("test_worker_processes"), 3u);

  Engine warm(store, snapshot);
  registerVerification(warm, Target::native(), limited);
  auto cached = verify(warm, Policy::Tested, 1);
  ASSERT_EQ(cached.evidence.size(), 3u);
  for (size_t i = 0; i < report.evidence.size(); ++i)
    EXPECT_EQ(cached.evidence[i].value(), report.evidence[i].value());
  EXPECT_EQ(warm.stats("run_test").reused, 2u);
  EXPECT_EQ(warm.events("test_worker_processes"), 1u);
}

TEST(Verification, MalformedTestAndForgedStatusFailClosed) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(distance, unary, x));
  auto id = testFor(distance);
  tx.put(Node(id, NodeKind::Test,
              Object{{"subject", distance.str()},
                     {"args", Array{1}},
                     {"expected", 2},
                     {"status", "passed"}},
              {{distance, DependencyKind::Implementation}}));
  Engine invalid(store, tx.preview());
  EXPECT_FALSE(check(invalid).ok());
  tx.put(Node(id, NodeKind::Proof, Object{{"status", "proven"}}));
  Engine forged(store, tx.preview());
  registerVerification(forged, Target::native(), runner);
  EXPECT_FALSE(verify(forged).ok());
  tx.put(makeTest(id, distance, {true}, 1));
  Engine wrongType(store, tx.preview());
  EXPECT_FALSE(check(wrongType).ok());
}
} // namespace
} // namespace graphc::test
