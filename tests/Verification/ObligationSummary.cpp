#include "graphc/Packages/Native.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
constexpr auto I = Type::I64, B = Type::Bool;
const auto entry = NodeID::named("summary.entry"), helper = NodeID::named("summary.helper");
const Value a = Array{"arg", 0}, b = Array{"arg", 1}, local = Array{"local", 0};
const Signature unary{{I}, I};
const Value call = Array{"call", helper.str(), a};
Object policy(Object rules = {}) {
  return {{"format", packages::Obligations}, {"operations", std::move(rules)}};
}
Object rule(std::string effect, Object fields = {}) {
  fields["effect"] = effect;
  fields["format"] = "graphc.operation/1";
  return fields;
}
Object check(Engine &engine, const Value &rules, std::string_view expected = {}) {
  registerVerification(engine, Target::native(), Runner{});
  Array outstanding;
  try {
    auto report = packages::checkObligations(engine, entry, rules, outstanding);
    EXPECT_TRUE(expected.empty()) << "expected " << expected;
    EXPECT_TRUE(outstanding.empty());
    return report;
  } catch (const Error &e) {
    EXPECT_EQ(e.code, expected) << e.what();
    return {{"error", e.code},
            {"message", e.what()},
            {"node", e.node},
            {"path", e.location ? e.location->path : ""},
            {"outstanding", std::move(outstanding)}};
  }
}
Object compare(Store &store, Snapshot view, const Value &rules,
               std::string_view expected = {}) {
  Engine cold(store, view), warm(store, view), oracle(store, view, CacheMode::Disabled);
  auto report = check(cold, rules, expected);
  EXPECT_EQ(check(warm, rules, expected), report);
  EXPECT_EQ(check(oracle, rules, expected), report);
  if (expected.empty()) {
    EXPECT_EQ(warm.stats("obligation_summary").executions, 0u);
    EXPECT_GT(warm.stats("obligation_summary").reused, 0u);
    EXPECT_EQ(warm.events("obligation_walk"), 0u);
  }
  EXPECT_EQ(oracle.events("obligation_walk"), 1u);
  return report;
}

TEST(ObligationSummary, EquivalentTransferReusesCallerAndRechecksIndependentLimits) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(helper, unary, a));
  tx.put(makeFunction(entry, unary, call));
  auto initial = tx.commit();
  auto rules = policy();
  rules["params"] = Array{Object{{"unit", "Bytes"}}};
  rules["result"] = Object{{"unit", "Bytes"}};
  auto before = compare(store, initial, rules);

  auto edit = store.begin();
  edit.put(makeFunction(helper, unary, Array{"let", 42, a}));
  auto changed = edit.commit();
  Engine warm(store, changed), oracle(store, changed, CacheMode::Disabled);
  EXPECT_EQ(check(warm, rules), before);
  EXPECT_EQ(check(oracle, rules), before);
  EXPECT_EQ(warm.stats("obligation_summary").executedNodes, std::vector<NodeID>{helper});
  EXPECT_EQ(warm.stats("obligation_summary").unchangedOutputs, 1u);
  EXPECT_EQ(warm.stats("obligation_shape").executions, 2u);
  EXPECT_EQ(warm.stats("obligation_summary").reused, 1u);

  auto wrong = store.begin();
  wrong.put(makeFunction(helper, unary, 0));
  compare(store, wrong.preview(), rules, "semantic_unit");
  wrong.put(makeFunction(helper, unary, call));
  compare(store, wrong.preview(), rules, "obligation_unknown");
  // A tiny DAG represents more than 100,000 expression visits when expanded.
  auto child = helper;
  wrong.put(makeFunction(helper, unary, a));
  for (int i = 0; i != 16; ++i) {
    auto id = NodeID::named("double." + std::to_string(i));
    Value use = Array{"call", child.str(), a};
    wrong.put(makeFunction(id, unary, Array{"add", use, use}));
    child = id;
  }
  wrong.put(makeFunction(entry, unary, Array{"call", child.str(), a}));
  compare(store, wrong.preview(), rules, "obligation_unknown");
}

TEST(ObligationSummary, ExpandedVisitPolicySurvivesTransferReuseAndClassifiedLoops) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(helper, unary, a));
  tx.put(makeFunction(entry, unary, call));
  auto initial = tx.commit();
  auto rules = policy();
  rules["analysis_visits"] = 3;
  auto first = compare(store, initial, rules);
  EXPECT_EQ(first.at("analysis_visits"), Value(3));
  auto edit = store.begin();
  edit.put(makeFunction(helper, unary, Array{"let", 42, a}));
  auto changed = edit.commit();
  compare(store, changed, rules, "obligation_unknown");
  rules["analysis_visits"] = 5;
  auto later = compare(store, changed, rules);
  EXPECT_EQ(later.at("analysis_visits"), Value(5));
  EXPECT_NE(later.at("policy"), first.at("policy"));

  // The range and seed are public. The first step loads the classified
  // argument and a second pass is required to establish the fixed point.
  auto loop = store.begin();
  loop.put(makeFunction(helper, unary, a));
  loop.put(makeFunction(entry, unary, Array{"fold", 1, 1, 0, call}));
  auto current = loop.commit();
  Object secret{{"labels", Array{"Private"}}};
  rules["params"] = Array{secret};
  rules["result"] = secret;
  rules["analysis_visits"] = 9;
  auto repeated = compare(store, current, rules);
  EXPECT_EQ(repeated.at("analysis_visits"), Value(9));
  rules["analysis_visits"] = 8;
  compare(store, current, rules, "obligation_unknown");
  for (int bad : {0, 250001}) {
    rules["analysis_visits"] = bad;
    for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
      Engine engine(store, current, mode);
      (void)check(engine, rules, "obligation_policy");
    }
  }
}

TEST(ObligationSummary, ProjectLabelsControlDependenciesAndPendingResults) {
  Store store(":memory:");
  auto tx = store.begin();
  const Object secret{{"labels", Array{"Private"}}};
  tx.put(makeFunction(helper, unary, a));
  tx.put(makeFunction(entry, unary, call));
  auto rules = policy();
  compare(store, tx.preview(), rules);
  rules["params"] = Array{secret};
  compare(store, tx.preview(), rules, "information_flow");
  rules["result"] = secret;
  compare(store, tx.preview(), rules);

  Signature reader{{}, I, {true}};
  tx.put(makeFunction(helper, reader, Array{"input_length"}));
  tx.put(makeFunction(entry, reader, Array{"call", helper.str()}));
  rules = policy();
  compare(store, tx.preview(), rules);
  rules["input_labels"] = Array{"Private"};
  compare(store, tx.preview(), rules, "information_flow");

  Signature get{{}, I, {}, {{"pkg.read", {{}, I}}}};
  tx.put(makeFunction(helper, get, Array{"external", "pkg.read"}));
  auto outer = get;
  outer.parameters = {B};
  tx.put(makeFunction(entry, outer, Array{"if", a, Array{"call", helper.str()}, 0}));
  rules = policy({{"pkg.read", rule("read")}});
  compare(store, tx.preview(), rules);
  rules["params"] = Array{secret};
  rules["result"] = secret;
  compare(store, tx.preview(), rules, "information_flow");

  auto result = Type::result(I, I);
  tx.put(makeFunction(helper, {{result}, result}, a));
  tx.put(makeFunction(entry, {{result}, result}, call));
  compare(store, tx.preview(), policy());
  tx.put(makeFunction(entry, {{result}, I}, Array{"let", call, 0}));
  auto issue = compare(store, tx.preview(), policy(), "unchecked_result");
  ASSERT_EQ(issue.at("outstanding").array().size(), 1u);
  EXPECT_EQ(issue.at("outstanding").array()[0].at("acquired_by"), Value("argument"));
}

TEST(ObligationSummary, TransferTicketsAndPendingConditionalTransitionsAcrossHelpers) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature start{{}, I, {}, {{"pkg.start", {{}, I}}}};
  Signature step{{I}, B, {}, {{"pkg.step", {{I}, B}}}};
  Signature finish{{I}, B, {}, {{"pkg.finish", {{I}, B}}}};
  Signature abort{{I}, B, {}, {{"pkg.abort", {{I}, B}}}};
  Signature main{{}, B};
  for (auto *sig : {&start, &step, &finish, &abort})
    main.capabilities.insert(sig->capabilities.begin(), sig->capabilities.end());
  auto create = NodeID::named("create"), join = NodeID::named("join"),
       cancel = NodeID::named("cancel");
  tx.put(makeFunction(create, start, Array{"external", "pkg.start"}));
  tx.put(makeFunction(helper, step, Array{"not", Array{"external", "pkg.step", a}}));
  tx.put(makeFunction(join, finish, Array{"external", "pkg.finish", a}));
  tx.put(makeFunction(cancel, abort, Array{"external", "pkg.abort", a}));
  auto choice = Array{"if", Array{"call", helper.str(), local},
                      Array{"call", cancel.str(), local}, Array{"call", join.str(), local}};
  tx.put(makeFunction(entry, main, Array{"let", Array{"call", create.str()}, choice}));
  auto use = [](std::string from, std::string action) {
    return rule("lifecycle",
                {{"use", Object{{"kind", "work"}, {"from", from}, {"finish", action}}}});
  };
  Object ops{{"pkg.start", rule("lifecycle", {{"start", Object{{"kind", "work"},
                                                               {"state", "busy"},
                                                               {"role", "task"},
                                                               {"capacity", 1},
                                                               {"overflow", "reject"}}}})},
             {"pkg.step", rule("lifecycle", {{"use", Object{{"kind", "work"},
                                                            {"from", "busy"},
                                                            {"to", "done"},
                                                            {"failure", "failed"}}}})},
             {"pkg.finish", use("done", "join")},
             {"pkg.abort", use("failed", "cancel_join")}};
  auto view = tx.preview();
  auto report = compare(store, view, policy(ops));
  EXPECT_EQ(report.at("peak_live"), Value(1));
  EXPECT_EQ(report.at("acquisition_sites"), Value(1));
  EXPECT_EQ(report.at("max_calls").object().size(), 4u);
  ops["pkg.abort"] = use("busy", "cancel_join");
  auto failure = compare(store, view, policy(ops), "protocol_state");
  EXPECT_EQ(failure.at("node"), Value(cancel.str()));
  EXPECT_EQ(failure.at("outstanding").array().front().at("state"), Value("failed"));
  ops["pkg.abort"] = use("failed", "cancel_join");
  tx.put(makeFunction(helper, step, Array{"external", "pkg.step", a}));
  compare(store, tx.preview(), policy(ops), "protocol_state");
}

TEST(ObligationSummary, RetryAliasesAndWholePathBudgetsIncludeReusedCalls) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature send{{I}, I, {}, {{"pkg.send", {{I}, I}}}};
  Signature main{{I, I}, I, {}, send.capabilities};
  tx.put(makeFunction(helper, send, Array{"external", "pkg.send", a}));
  tx.put(makeFunction(entry, main, Array{"add", call, call}));
  auto pay = rule("irreversible",
                  {{"retry", "keyed"}, {"key", 0}, {"max_attempts", 2}, {"timeout_ms", 20}});
  auto rules = policy({{"pkg.send", pay}});
  rules["deadline_ms"] = 40;
  auto view = tx.preview();
  auto report = compare(store, view, rules);
  EXPECT_EQ(report.at("max_calls").at("pkg.send"), Value(2));
  EXPECT_EQ(report.at("reserved_ms"), Value(40));
  rules["deadline_ms"] = 39;
  compare(store, view, rules, "deadline");
  rules["deadline_ms"] = 40;
  pay["max_attempts"] = 1;
  rules["operations"] = Object{{"pkg.send", pay}};
  compare(store, view, rules, "retry_limit");
  pay["max_attempts"] = 2;
  rules["operations"] = Object{{"pkg.send", pay}};
  tx.put(makeFunction(entry, main, Array{"add", call, Array{"call", helper.str(), b}}));
  compare(store, tx.preview(), rules, "retry_key");
}

TEST(ObligationSummary, FreshBindingsRemainDistinctEvenWhenBothArmsReuseTheSameAcquisition) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature begin{{}, I, {}, {{"pkg.start", {{}, I}}}};
  Signature main{{B}, I, {}, begin.capabilities};
  tx.put(makeFunction(helper, begin, Array{"external", "pkg.start"}));
  Value acquire = Array{"call", helper.str()};
  tx.put(makeFunction(entry, main, Array{"if", a, acquire, acquire}));
  auto start = Object{{"kind", "job"},
                      {"state", "active"},
                      {"role", "task"},
                      {"capacity", 2},
                      {"overflow", "reject"}};
  auto rules = policy({{"pkg.start", rule("lifecycle", {{"start", start}})}});
  auto failed = compare(store, tx.preview(), rules, "obligation_join");
  auto &paths = failed.at("outstanding").array();
  ASSERT_EQ(paths.size(), 2u);
  EXPECT_NE(paths[0].at("ticket"), paths[1].at("ticket"));
}

TEST(ObligationSummary, RestrictRuleDependenciesAndRecheckCombinedCallCosts) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature read{{}, I, {}, {{"pkg.read", {{}, I}}}};
  auto main = read;
  main.capabilities.emplace("pkg.other", CallInterface{{}, I});
  tx.put(makeFunction(helper, read, Array{"external", "pkg.read"}));
  Value load = Array{"call", helper.str()}, other = Array{"external", "pkg.other"};
  tx.put(makeFunction(entry, main, Array{"add", load, other}));
  auto view = tx.preview();
  auto readRule = rule("read", {{"timeout_ms", 10}});
  auto rules = policy({{"pkg.read", readRule}, {"pkg.other", readRule}});
  rules["deadline_ms"] = 100;
  auto initial = compare(store, view, rules);
  EXPECT_EQ(initial.at("reserved_ms"), Value(20));
  rules["operations"] =
      Object{{"pkg.read", readRule}, {"pkg.other", rule("read", {{"timeout_ms", 15}})}};
  Engine warm(store, view), oracle(store, view, CacheMode::Disabled);
  auto report = check(warm, rules);
  EXPECT_EQ(report, check(oracle, rules));
  EXPECT_EQ(report.at("reserved_ms"), Value(25));
  EXPECT_EQ(warm.stats("obligation_summary").executedNodes, std::vector<NodeID>{entry});
  EXPECT_EQ(warm.stats("obligation_summary").reused, 1u);

  // Both operations are individually within 256. Together they exceed
  // the per-invocation budget, including the child's bounded fold.
  tx.put(
      makeFunction(helper, read, Array{"fold", 256, 256, 0, Array{"external", "pkg.read"}}));
  rules["deadline_ms"] = 5000;
  compare(store, tx.preview(), rules, "obligation_limit");
}
TEST(ObligationSummary, ServiceLabelsPersistAcrossTheStateChannel) {
  const Object secret{{"labels", Array{"Private"}}};
  auto rules = policy();
  rules["result"] = secret;
  EXPECT_THROW(packages::checkStateClassification(rules), Error);
  rules["params"] = Array{secret, Object{}};
  EXPECT_THROW(packages::checkStateClassification(rules), Error);
  rules["params"] = Array{Object{}, secret};
  EXPECT_NO_THROW(packages::checkStateClassification(rules));
}

} // namespace
} // namespace graphc::test
