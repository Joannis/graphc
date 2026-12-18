#include "../TestStore.h"
#include "graphc/API/Session.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto helper = NodeID::named("bounds.increment");
const auto nested = NodeID::named("bounds.nested");
const auto branch = NodeID::named("bounds.choice");
const Value arg = Array{"arg", 0}, local = Array{"local", 0};
const Signature unary{{Type::I64}, Type::I64};

struct ResourceBounds : ::testing::Test {
  TemporaryStore tmp;
  Store store{tmp.file};
  Session api{store, {.runner = runner}};
  Session disabled{store, {.runner = runner, .cache = CacheMode::Disabled}};

  void SetUp() override {
    auto tx = store.begin();
    tx.put(makeFunction(helper, unary, Array{"add", arg, 1}));
    auto call = [](Value x) { return Array{"call", helper.str(), x}; };
    tx.put(makeFunction(branch, unary,
                        Array{"if", Array{"lt", arg, 8}, call(arg), call(call(arg))}));
    Value body = Array{"fold", 8, arg, local, call(local)};
    tx.put(makeFunction(nested, unary, Array{"fold", 8, arg, 0, body}));
    (void)tx.commit();
  }

  Value get(Session &session, NodeID subject, Value sizes = {}, Object constraints = {}) {
    Object args{
        {"id", subject.str()}, {"verbose", true}, {"constraints", std::move(constraints)}};
    if (!sizes.isNull())
      args["sizes"] = sizes;
    return session.call("stdlib.estimate_resources", args);
  }
  static Value first(const Value &response) { return response.at("items").array().front(); }
  static Value sizes(int n) { return Object{{"arguments", Array{n}}}; }
};

TEST_F(ResourceBounds, WorstBranchAndNestedTripCountsIncludeRepeatedCalls) {
  auto choice = first(get(api, branch)).at("resources");
  EXPECT_EQ(choice.at("execution_steps").at("upper"), 13);
  EXPECT_EQ(choice.at("comparisons").at("upper"), 1);
  EXPECT_EQ(choice.at("calls").at("upper"), 2);
  EXPECT_EQ(choice.at("call_depth").at("upper"), 2);
  for (int n : {0, 1, 4, 8, 12}) {
    auto estimate = first(get(api, nested, sizes(n)));
    auto &cost = estimate.at("resources");
    int trips = std::min(n, 8);
    EXPECT_EQ(cost.at("calls").at("upper"), trips * trips);
    EXPECT_EQ(cost.at("loop_iterations").at("upper"), trips + trips * trips);
    EXPECT_EQ(cost.at("execution_steps").at("upper"), 3 + trips * (4 + trips * 6));
    EXPECT_EQ(cost.at("complexity").at("upper"), trips ? "quadratic" : "constant");
    EXPECT_EQ(cost.at("memory_complexity").at("upper"), "constant");
    EXPECT_EQ(estimate, first(get(disabled, nested, sizes(n))));
  }
  auto rejected = first(get(api, nested, sizes(4), {{"max_execution_steps", 114}}));
  EXPECT_EQ(rejected.at("obligations").array().front().at("code"), "resource_bound_exceeded");
  auto nonscalar = first(get(api, nested, sizes(4),
                             {{"time_complexity", Object{{"degree", 1}, {"log_power", 4}}}}));
  EXPECT_EQ(nonscalar.at("obligations").array().front().at("code"),
            "resource_bound_exceeded");
}

TEST_F(ResourceBounds, OnlyAffectedSizesAndCallersLoseTheirBoundEvidence) {
  auto before = get(api, nested, sizes(4));
  auto repeat = get(api, nested, sizes(4));
  EXPECT_EQ(first(before), first(repeat));
  EXPECT_EQ(repeat.at("stats").at("query_executions"), 0);
  auto pin = first(before).at("resource_evidence");
  auto other = first(get(api, nested, sizes(5))).at("resource_evidence");
  EXPECT_NE(pin.at("key"), other.at("key"));
  EXPECT_NE(pin.at("artifact"), other.at("artifact"));
  auto tx = store.begin();
  tx.put(makeFunction(branch, unary, 0));
  (void)tx.commit();
  auto unrelated = get(api, nested, sizes(4));
  EXPECT_EQ(first(unrelated), first(before));
  EXPECT_EQ(unrelated.at("stats").at("query_executions"), 0);
  auto edit = store.begin();
  edit.put(makeFunction(helper, unary, Array{"add", Array{"add", arg, 0}, 1}));
  (void)edit.commit();
  auto inspected =
      api.call("stdlib.get_evidence", Object{{"id", nested.str()}, {"sizes", sizes(4)}});
  EXPECT_EQ(first(inspected).at("resource_evidence").at("status"), "not_evaluated");
  EXPECT_EQ(inspected.at("stats").at("query_executions"), 0);
  auto changed = get(api, nested, sizes(4));
  EXPECT_NE(first(changed).at("resource_evidence"), pin);
  EXPECT_EQ(first(changed).at("resources").at("execution_steps").at("upper"), 147);
  EXPECT_EQ(changed.at("stats").at("queries").at("library_bounds").at("executed"), 1);
  EXPECT_EQ(first(changed), first(get(disabled, nested, sizes(4))));
  EXPECT_EQ(get(api, nested, sizes(4)).at("stats").at("query_executions"), 0);
}

TEST_F(ResourceBounds, OverflowRecursionAndExpansionLimitsDoNotBecomeNumericPromises) {
  auto tx = store.begin();
  auto big = NodeID::named("bounds.overflow"), cycle = NodeID::named("bounds.cycle");
  Value repeated = Array{"call", helper.str(), 0};
  for (int i = 0; i < 3; ++i)
    repeated = Array{"fold", MaxIterations, arg, 0, repeated};
  tx.put(makeFunction(big, unary, repeated));
  tx.put(makeFunction(cycle, unary, Array{"call", cycle.str(), arg}));
  auto prev = helper;
  for (int i = 0; i < 13; ++i) {
    auto next = NodeID::named("bounds.fanout." + std::to_string(i));
    Value call = Array{"call", prev.str(), arg};
    tx.put(makeFunction(next, unary, Array{"add", call, call}));
    prev = next;
  }
  (void)tx.commit();
  for (auto id : {big, cycle, prev}) {
    auto response = first(get(api, id, {}, {{"execution_steps", 1000000}}));
    EXPECT_EQ(response.at("obligations").array().front().at("code"),
              "resource_bound_unknown");
    auto &cost = response.at("resources");
    EXPECT_EQ(cost.at("execution_steps").at("basis"), "unknown");
    EXPECT_FALSE(cost.at("calls").find("upper"));
    if (id == big)
      EXPECT_EQ(cost.at("complexity").at("upper"), "cubic");
    else
      EXPECT_EQ(response.at("resource_evidence").at("unresolved"),
                id == cycle ? "recursive_call_graph" : "analysis_limit");
    EXPECT_EQ(response, first(get(disabled, id, {}, {{"execution_steps", 1000000}})));
  }
}

TEST_F(ResourceBounds, SizeAssumptionsMustHaveAnEnforceableDomain) {
  auto count = NodeID::named("bounds.byte_count");
  auto tx = store.begin();
  tx.put(makeFunction(count, {{}, Type::I64, {.input = true}}, Array{"input_length"}));
  (void)tx.commit();
  for (auto v : {sizes(-1), sizes(MaxIterations + 1), Value(Object{{"input_bytes", 1}}),
                 Value(Object{{"arguments", Array{Value{}}}}), Value(Object{{"other", 41}})})
    EXPECT_THROW(get(api, helper, v), Error);
  EXPECT_THROW(get(api, count, Object{{"input_bytes", MaxInputBytes + 1}}), Error);
  EXPECT_THROW(get(api, helper, {}, {{"complexity", "fast"}}), Error);
  EXPECT_THROW(get(api, helper, {}, {{"comparisons", -1}}), Error);
}
} // namespace
} // namespace graphc::test
