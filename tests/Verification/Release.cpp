#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {

const auto fn = NodeID::named("unit"), app = NodeID::named("application");
const auto test = NodeID::named("integration"), unit = NodeID::named("unit test");
const Value arg = Array{"arg", 0};
const Signature sig{{Type::I64}, Type::I64};

Report release(Engine &engine) {
  registerVerification(engine, Target::native(), Runner{GRAPHC_RUNNER});
  return verify(engine, Policy::Release, 4);
}

TEST(Release, ReproductionUsesFreshLoweringThenReusesOnlyUnchangedUnits) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(fn, sig, Array{"add", arg, 1}));
  tx.put(makeFunction(app, sig, Array{"call", fn.str(), arg}));
  tx.put(makeTest(unit, fn, {41}, 42));
  tx.put(makeTest(test, app, {41}, 42, Object{}, TestSuite::Integration));
  auto snapshot = tx.commit();
  Engine cold(store, snapshot);
  auto report = release(cold);
  ASSERT_TRUE(report.ok());
  ASSERT_EQ(report.artifacts.size(), 2u);
  EXPECT_EQ(cold.stats("compile").executions, 2u);
  EXPECT_EQ(cold.stats("reproduce").executions, 2u);
  EXPECT_EQ(cold.events("reproduction_compile"), 2u);
  EXPECT_EQ(statistics(cold).at("compilation_executions").integer(), 4);
  for (auto &row : report.artifacts) {
    auto id = NodeID::parse(row.at("subject").string());
    EXPECT_EQ(row.at("object").string(), cold.run("compile", id).output.hex());
    EXPECT_EQ(row.at("status").string(), "passed");
  }
  Engine warm(store, snapshot);
  auto second = release(warm);
  EXPECT_TRUE(second.ok());
  EXPECT_EQ(report.artifacts, second.artifacts);
  EXPECT_EQ(statistics(warm).at("query_executions").integer(), 0);
  auto edit = store.begin();
  edit.put(makeFunction(fn, sig, Array{"sub", arg, -1}));
  Engine changed(store, edit.commit());
  ASSERT_TRUE(release(changed).ok());
  EXPECT_EQ(changed.stats("compile").executedNodes, (std::vector{fn}));
  EXPECT_EQ(changed.stats("reproduce").executedNodes, (std::vector{fn}));
  EXPECT_EQ(changed.stats("run_test").executions, 2u);
}

TEST(Release, MissingMislabelledOrFailingIntegrationCannotPass) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(fn, sig, arg));
  tx.put(makeFunction(app, sig, Array{"call", fn.str(), arg}));
  tx.put(makeTest(test, app, {1}, 1));
  Engine missing(store, tx.preview());
  auto report = release(missing);
  ASSERT_FALSE(report.ok());
  ASSERT_EQ(report.diagnostics.size(), 1u);
  EXPECT_EQ(report.diagnostics.front().at("error").string(), "missing_integration");
  EXPECT_EQ(missing.stats("reproduce").executions, 0u);
  auto base = tx.preview();
  tx.put(makeTest(test, fn, {1}, 1, Object{}, TestSuite::Integration));
  EXPECT_THROW(authorize(base, tx.preview(), Access::Implementation), Error);
  Engine leaf(store, tx.preview());
  EXPECT_FALSE(release(leaf).ok());
  tx.put(makeTest(test, app, {1}, 2, Object{}, TestSuite::Integration));
  Engine broken(store, tx.preview());
  EXPECT_FALSE(release(broken).ok());
  EXPECT_EQ(broken.stats("reproduce").executions, 0u);
  EXPECT_THROW(testNode(test, Object{{"subject", app.str()},
                                     {"args", Array{1}},
                                     {"expected", 1},
                                     {"suite", "arbitrary"}}),
               Error);
  auto explicitUnit = testNode(
      test,
      Object{{"subject", app.str()}, {"args", Array{1}}, {"expected", 1}, {"suite", "unit"}});
  EXPECT_EQ(explicitUnit.revision, base.at(test).revision);
}

} // namespace
} // namespace graphc::test
