#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("policy.helper"), G = NodeID::named("policy.application"),
           U = NodeID::named("policy.unit"), T = NodeID::named("policy.integration"),
           C = NodeID::named("policy.rule"), P = NodeID::named("policy.proof");
const Signature unary{{Type::I64}, Type::I64};
const Value x = Array{"arg", 0};
const Value same = Array{"eq", Array{"result"}, x};

Object document(Array requirements = {}) {
  return {{"format", "graphc.policy/1"}, {"require", std::move(requirements)}};
}

Report resolve(Engine &engine, const Value &policy) {
  registerVerification(engine, Target::native(), runner);
  return verify(engine, EvidencePolicy::parse(policy), 3);
}

TEST(Policy, AssertionReachabilityLocalsAndLoopStateProtectTheirHelpers) {
  Value call = Array{"call", G.str(), x};
  Value test = Array{"eq", call, 0}, guarded = Array{"assert", Array{"lt", x, 10}, x};
  Value local = Array{"local", 0};
  auto check = [&](Value body, bool sensitive = true) {
    Store store(":memory:");
    auto tx = store.begin();
    tx.put(makeFunction(F, unary, body));
    tx.put(makeFunction(G, unary, x));
    auto initial = tx.commit();
    Engine valid(store, initial);
    registerVerification(valid, Target::native(), runner);
    ASSERT_TRUE(verify(valid).ok());
    auto next = store.begin();
    next.put(makeFunction(G, unary, 0));
    auto candidate = next.preview();
    if (sensitive) {
      try {
        authorize(initial, candidate, Access::Implementation);
        FAIL() << "assertion helper change was allowed";
      } catch (const Error &e) {
        EXPECT_EQ(e.code, "protected");
        EXPECT_EQ(e.node, G.str());
      }
    } else {
      EXPECT_NO_THROW(authorize(initial, candidate, Access::Implementation));
    }
    EXPECT_NO_THROW(authorize(initial, candidate, Access::Specification));
  };
  check(Array{"if", test, guarded, x});
  check(Array{"if", test, x, guarded});
  check(Array{"let", call, Array{"assert", Array{"eq", local, 0}, x}});
  check(Array{"fold", 3, call, 0, guarded});
  check(Array{"fold", 3, 3, call, guarded});
  check(Array{"fold", 3, 3, 0, Array{"assert", Array{"lt", local, 10}, call}});
  check(Array{"field", Array{"record", Object{{"k", Array{"assert", test, x}}}}, "k"});

  check(Array{"if", true, guarded, call}, false);
  check(Array{"let", guarded, call}, false);
  check(Array{"assert", true, call}, false);
  check(Array{"add", guarded, call}, false);
  // A data array can resemble a call but carries no dependency.
  Value descriptor =
      Object{{"array", Object{{"enum", Array{"call", "none"}}}}, {"length", 2}};
  Value data = Array{"literal", descriptor, Array{"call", "none"}};
  check(Array{"assert", Array{"eq", data, data}, call}, false);
}

TEST(Policy, AssertionDependencyWalkHandlesConvergingPathsAndRecursion) {
  Store store(":memory:");
  auto tx = store.begin();
  auto call = [](NodeID id) { return Array{"call", id.str(), x}; };
  tx.put(makeFunction(F, unary, Array{"assert", Array{"ge", call(G), 0}, call(P)}));
  tx.put(makeFunction(G, unary, Array{"if", Array{"lt", x, 0}, call(U), call(T)}));
  tx.put(makeFunction(U, unary, Array{"if", true, call(T), call(G)}));
  tx.put(makeFunction(T, unary, x));
  tx.put(makeFunction(P, unary, x));
  auto initial = tx.commit();
  auto edit = store.begin();
  edit.put(makeFunction(P, unary, 1));
  EXPECT_NO_THROW(authorize(initial, edit.preview(), Access::Implementation));
  edit.put(makeFunction(T, unary, 0));
  EXPECT_THROW(authorize(initial, edit.preview(), Access::Implementation), Error);
  edit.put(makeFunction(U, unary, 0));
  EXPECT_THROW(authorize(initial, edit.preview(), Access::Implementation), Error);
}

TEST(Policy, AssertionHelpersAreProtectedThroughoutTheExecutableDepthBudget) {
  Store store(":memory:");
  auto tx = store.begin();
  auto fn = [](int64_t n) { return NodeID::named("depth" + std::to_string(n)); };
  auto call = [&](int64_t n) { return Array{"call", fn(n).str(), x}; };
  tx.put(makeFunction(fn(0), unary, Array{"assert", Array{"gt", call(1), 0}, x}));
  for (int64_t i = 1; i < MaxCallDepth; ++i)
    tx.put(makeFunction(fn(i), unary, call(i + 1)));
  tx.put(makeFunction(fn(MaxCallDepth), unary, x));
  auto initial = tx.commit();
  auto edit = store.begin();
  // The function at depth 256 is trapped before evaluating its body.
  edit.put(makeFunction(fn(MaxCallDepth), unary, 42));
  EXPECT_NO_THROW(authorize(initial, edit.preview(), Access::Implementation));
  // Shortening the path edits a reachable helper and needs review.
  edit.put(makeFunction(fn(MaxCallDepth - 1), unary, 42));
  EXPECT_THROW(authorize(initial, edit.preview(), Access::Implementation), Error);
}

TEST(Policy, CanonicalizationNormalizesOrderAndUnconditionalChecks) {
  auto one = document({"type_checked", "unit_tests_passed", "integration_tests_passed"});
  auto two = document({"integration_tests_passed", "effects_checked", "unit_tests_passed"});
  one["subjects"] =
      Object{{G.str(), Array{"contracts_verified", "integration_tests_passed"}}};
  two["subjects"] =
      Object{{G.str(), Array{"integration_tests_passed", "contracts_verified"}}};
  two["pins"] = Object{};
  auto a = EvidencePolicy::parse(one), b = EvidencePolicy::parse(two);
  ASSERT_TRUE(a.digest());
  EXPECT_EQ(a.digest(), b.digest());
  EXPECT_EQ(a.value(), b.value());
  EXPECT_EQ(a.digest(), EvidencePolicy::parse(a.value()).digest());
  EXPECT_TRUE(a.global().contains(Requirement::Type));
  EXPECT_TRUE(a.global().contains(Requirement::Effects));
  EXPECT_FALSE(a.global().contains(Requirement::Contract));
  EXPECT_TRUE(a.subjects().at(G).contains(Requirement::Contract));
  one["public_interface"] = Digest{}.hex();
  EXPECT_NE(a.digest(), EvidencePolicy::parse(one).digest());
  two["pins"] = Object{{T.str(), Digest{}.hex()}};
  EXPECT_NE(a.digest(), EvidencePolicy::parse(two).digest());
  EXPECT_FALSE(EvidencePolicy(Policy::Release).digest());
}

TEST(Policy, InvalidDeclarationsNeverFallBackToABuiltin) {
  for (const auto &bad : Array{Object{}, Object{{"format", EvidencePolicy::Format}},
                               document({"effects_checked", "effects_checked"}),
                               document({"tests"}), document({true})})
    EXPECT_THROW(EvidencePolicy::parse(bad), Error);
  for (auto &[key, value] :
       Object{{"format", "graphc.policy/2"},
              {"pin", Object{}},
              {"require", Object{}},
              {"public_interface", "abcd"},
              {"pins", Object{{T.str(), "bad"}}},
              {"subjects", Object{{"bad", Array{"contracts_verified"}}}}}) {
    auto item = document();
    item[key] = value;
    EXPECT_THROW(EvidencePolicy::parse(item), Error);
  }
  for (const auto &bad : Array{Array{}, Array{"type_checked"}, Array{"reproducible_artifact"},
                               Array{"contracts_verified", "contracts_verified"}}) {
    auto item = document();
    item["subjects"] = Object{{F.str(), bad}};
    EXPECT_THROW(EvidencePolicy::parse(item), Error);
  }
}

TEST(Policy, ExactPinsRejectMissingOrReplacedSpecificationsBeforeTestExecution) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, x));
  tx.put(makeTest(U, F, {1}, 1));
  tx.put(makeContract(C, F, true, same));
  tx.put(makeProof(P, C));
  auto snapshot = tx.commit();
  auto policy = document({"unit_tests_passed", "contracts_verified"});
  auto pins = Object{{U.str(), snapshot.at(U).revision.hex()},
                     {C.str(), snapshot.at(C).revision.hex()}};
  policy["pins"] = pins;
  auto reject = [&](const Snapshot &candidate, NodeID id) {
    Engine engine(store, candidate, CacheMode::Disabled);
    auto report = resolve(engine, policy);
    ASSERT_FALSE(report.ok());
    ASSERT_EQ(report.diagnostics.size(), 1u);
    EXPECT_EQ(report.diagnostics[0].at("error"), Value("pin_mismatch"));
    EXPECT_EQ(report.diagnostics[0].at("node"), Value(id.str()));
    EXPECT_EQ(statistics(engine).at("query_executions"), Value(0));
  };
  auto edit = store.begin();
  edit.erase(U);
  reject(edit.preview(), U);
  edit.put(makeTest(U, F, {2}, 2));
  reject(edit.preview(), U);
  edit.put(makeTest(U, F, {1}, 1, Object{{"name", "renamed"}}));
  auto renamed = edit.preview();
  Engine accepted(store, renamed);
  EXPECT_TRUE(resolve(accepted, policy).ok());
  edit.put(makeContract(C, F, true, true));
  reject(edit.preview(), C);
  // A pin on a proof UUID or on an ordinary function cannot pin a theorem.
  for (auto id : {F, P}) {
    policy["pins"] = Object{{id.str(), snapshot.at(id).revision.hex()}};
    reject(snapshot, id);
  }
}

TEST(Policy, SubjectRequirementsCannotBeMetByAnotherFunctionOrSuite) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, x));
  tx.put(makeFunction(G, unary, Array{"call", F.str(), x}));
  tx.put(makeTest(U, F, {3}, 3));
  tx.put(makeTest(T, G, {4}, 4, Object{}, TestSuite::Integration));
  tx.put(makeContract(C, F, true, same));
  auto snapshot = tx.commit();
  auto policy = document({"reproducible_artifact"});
  policy["subjects"] = Object{{F.str(), Array{"integration_tests_passed"}},
                              {G.str(), Array{"unit_tests_passed", "contracts_verified"}}};
  Engine engine(store, snapshot);
  auto report = resolve(engine, policy);
  EXPECT_FALSE(report.ok());
  EXPECT_EQ(report.diagnostics.size(), 3u);
  EXPECT_EQ(engine.stats("reproduce").executions, 0u);
  std::map<std::string, std::string> missing;
  for (auto &diag : report.diagnostics)
    missing[diag.at("error").string()] = diag.at("node").string();
  EXPECT_EQ(missing["missing_test"], G.str());
  EXPECT_EQ(missing["missing_contract"], G.str());
  EXPECT_EQ(missing["missing_integration"], F.str());

  policy["subjects"] = Object{{G.str(), Array{"integration_tests_passed"}},
                              {F.str(), Array{"unit_tests_passed", "contracts_verified"}}};
  Engine covered(store, snapshot);
  auto ok = resolve(covered, policy);
  EXPECT_TRUE(ok.ok());
  EXPECT_EQ(covered.stats("run_test").executions, 0u);
  EXPECT_EQ(covered.stats("verify_contract").executions, 0u);
  EXPECT_EQ(covered.stats("reproduce").executions, 2u);
  Engine fresh(store, snapshot, CacheMode::Disabled);
  auto reference = resolve(fresh, policy);
  EXPECT_TRUE(reference.ok());
  EXPECT_EQ(ok.artifacts, reference.artifacts);
  ASSERT_EQ(ok.evidence.size(), reference.evidence.size());
  for (size_t i = 0; i < ok.evidence.size(); ++i)
    EXPECT_EQ(ok.evidence[i].value(), reference.evidence[i].value());
  auto broken = store.begin();
  broken.put(makeTest(NodeID::named("extra"), F, {0}, 3));
  Engine error(store, broken.preview());
  auto failure = resolve(error, policy);
  EXPECT_FALSE(failure.ok());
  EXPECT_TRUE(failure.artifacts.empty());
}

TEST(Policy, ReproductionCanBeRequiredWithoutIntegrationAndMissingFunctionsFail) {
  Store store(":memory:");
  auto policy = document({"reproducible_artifact"});
  Engine empty(store, store.head());
  EXPECT_FALSE(resolve(empty, policy).ok());
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, x));
  auto snapshot = tx.commit();
  Engine simple(store, snapshot);
  auto ok = resolve(simple, policy);
  EXPECT_TRUE(ok.ok());
  EXPECT_EQ(ok.artifacts.size(), 1u);
  policy["subjects"] = Object{{G.str(), Array{"unit_tests_passed"}}};
  Engine invalid(store, snapshot);
  auto error = resolve(invalid, policy);
  ASSERT_EQ(error.diagnostics.size(), 1u);
  EXPECT_EQ(error.diagnostics[0].at("error"), Value("missing_subject"));
}
} // namespace
} // namespace graphc::test
