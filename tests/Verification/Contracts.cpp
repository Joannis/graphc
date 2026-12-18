#include "graphc/Verification/Verification.h"
#include <algorithm>
#include <array>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("fn"), G = NodeID::named("caller"),
           CF = NodeID::named("fn.ensures"), CG = NodeID::named("caller.ensures"),
           PG = NodeID::named("caller.proof"), TF = NodeID::named("fn.test"),
           TG = NodeID::named("caller.test");
const Value x = Array{"arg", 0}, result = Array{"result"};
const Signature unary{{Type::I64}, Type::I64};

Evidence establish(Value body, Value pre, Value post, Signature sig = unary,
                   SolverOptions opts = {.timeoutMs = 15000}) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, sig, body));
  tx.put(makeContract(CF, F, pre, post));
  Engine engine(store, tx.preview());
  registerVerification(engine, Target::native(), runner, opts);
  auto report = verify(engine, Policy::Critical);
  if (!report.diagnostics.empty())
    throw Error("diagnostic", report.diagnostics.front().at("message").string());
  return report.evidence.at(0);
}

TEST(Contracts, ConcreteWitnessUsesUnsignedArgumentOrderAndSurvivesReplay) {
  // There are many satisfying assignments. Prefer false in both Boolean
  // positions, a small positive integer over a negative one, and then the
  // first bit pattern among the remaining negative integers.
  Store store(":memory:");
  auto tx = store.begin();
  Signature sig{{Type::Bool, Type::I64, Type::Bool, Type::I64}, Type::I64};
  Value a = Array{"arg", 1}, flag = Array{"arg", 2}, b = Array{"arg", 3};
  Value first = Array{"or", Array{"lt", a, 0}, Array{"ge", a, 3}};
  Value last = Array{"and", Array{"lt", b, 0}, Array{"ne", b, INT64_MIN}};
  Value pre = Array{"or", x, Array{"and", first, Array{"or", flag, last}}};
  tx.put(makeFunction(F, sig, Array{"add", a, b}));
  tx.put(makeContract(CF, F, pre, false));
  auto snapshot = tx.commit();
  auto target = Target::native();
  auto check = [&](CacheMode mode, bool warm) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, target, runner);
    auto report = verify(engine, Policy::Critical);
    EXPECT_FALSE(report.ok());
    auto evidence = report.evidence.at(0);
    EXPECT_EQ(evidence.status, Status::Disproven);
    EXPECT_TRUE(evidence.reusable);
    const auto &example = evidence.details.at("counterexample");
    EXPECT_TRUE(example.at("canonical").boolean());
    EXPECT_EQ(example.at("args"), Value(Array{false, 3, false, INT64_MIN + 1}));
    EXPECT_EQ(example.at("actual").integer(), INT64_MIN + 4);
    EXPECT_EQ(engine.events("solver_check") == 0, warm);
    EXPECT_EQ(runner.execute(engine, F, example.at("args").array()), example.at("actual"));
    return evidence.value();
  };
  auto firstRun = check(CacheMode::Persistent, false);
  EXPECT_EQ(check(CacheMode::Persistent, true), firstRun);
  EXPECT_EQ(check(CacheMode::Disabled, false), firstRun);
}

TEST(Contracts, WrappingArithmeticAndSignedCounterexampleReplay) {
  Value plusOne = Array{"add", x, 1};
  Value grows = Array{"gt", result, x};
  auto e = establish(plusOne, true, grows);
  ASSERT_EQ(e.status, Status::Disproven);
  auto &example = e.details.at("counterexample");
  EXPECT_EQ(example.at("args"), Value(Array{INT64_MAX}));
  EXPECT_EQ(example.at("actual").integer(), INT64_MIN);
  EXPECT_EQ(example.at("reason").string(), "postcondition");
  EXPECT_FALSE(example.at("abstract").boolean());
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, plusOne));
  Engine native(store, tx.preview());
  registerCompiler(native, Target::native());
  EXPECT_EQ(runner.execute(native, F, example.at("args").array()), example.at("actual"));
  EXPECT_EQ(establish(plusOne, Array{"lt", x, INT64_MAX}, grows).status, Status::Proven);
  EXPECT_EQ(establish(plusOne, true, Array{"eq", result, plusOne}).status, Status::Proven);
  EXPECT_EQ(establish(Array{"rem", -7, 2}, true, Array{"eq", result, -1}).status,
            Status::Proven);
  EXPECT_EQ(establish(Array{"div", -7, 2}, true, Array{"eq", result, -3}).status,
            Status::Proven);
}

TEST(Contracts, DivisionAssertionsBranchesAndPreconditionSafety) {
  Value quotient = Array{"div", 1, x};
  Value nonzero = Array{"ne", x, 0};
  auto div = establish(quotient, true, true);
  ASSERT_EQ(div.status, Status::Disproven);
  EXPECT_EQ(div.details.at("counterexample").at("args"), Value(Array{0}));
  EXPECT_EQ(div.details.at("counterexample").at("reason").string(), "division");
  EXPECT_EQ(establish(quotient, nonzero, true).status, Status::Proven);
  EXPECT_EQ(establish(Array{"if", nonzero, quotient, 0}, true, true).status, Status::Proven);
  EXPECT_EQ(establish(Array{"rem", INT64_MIN, -1}, true, true).status, Status::Disproven);
  EXPECT_EQ(establish(Array{"div", INT64_MIN, -1}, true, true).status, Status::Disproven);
  auto assertion = establish(Array{"assert", nonzero, x}, true, true);
  ASSERT_EQ(assertion.status, Status::Disproven);
  EXPECT_EQ(assertion.details.at("counterexample").at("reason").string(), "assertion");
  EXPECT_EQ(establish(x, Array{"eq", quotient, 1}, true).status, Status::Disproven);
  EXPECT_EQ(establish(x, true, Array{"eq", quotient, 0}).status, Status::Disproven);
  EXPECT_EQ(establish(x, false, true).status, Status::Unsupported);
  EXPECT_EQ(
      establish(Array{"not", x}, true, Array{"ne", x, result}, {{Type::Bool}, Type::Bool})
          .status,
      Status::Proven);
}

const Evidence &lookup(const Report &report, NodeID obligation) {
  for (const auto &entry : report.evidence)
    if (entry.obligation == obligation)
      return entry;
  throw Error("test", "missing evidence", obligation.str());
}

TEST(Contracts, VerifiedBoundaryReusesOnlyTheCallersProof) {
  Store store(":memory:");
  auto tx = store.begin();
  auto increment = Array{"add", x, 1};
  auto statement = Array{"eq", result, increment};
  tx.put(makeFunction(F, unary, increment));
  tx.put(makeContract(CF, F, true, statement));
  tx.put(makeFunction(G, unary, Array{"add", Array{"call", F.str(), x}, 1}));
  tx.put(makeContract(CG, G, true, Array{"eq", result, Array{"add", x, 2}}, {CF}));
  tx.put(makeProof(PG, CG));
  tx.put(makeTest(TF, F, {40}, 41));
  tx.put(makeTest(TG, G, {40}, 42));
  auto run = [](Engine &engine) {
    registerVerification(engine, Target::native(), runner);
    return verify(engine, Policy::Critical);
  };
  Engine cold(store, tx.commit());
  auto before = run(cold);
  ASSERT_TRUE(before.ok());
  EXPECT_EQ(lookup(before, PG).status, Status::Proven);
  EXPECT_EQ(cold.events("solver_check"), 2u);
  auto edit = store.begin();
  edit.put(makeFunction(F, unary, Array{"sub", x, -1}));
  Engine changed(store, edit.commit());
  auto after = run(changed);
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(changed.stats("verify_contract").executedNodes, (std::vector{CF}));
  EXPECT_EQ(changed.stats("verify_proof").executions, 0u);
  EXPECT_EQ(changed.events("solver_check"), 1u);
  EXPECT_NE(lookup(before, CF).key, lookup(after, CF).key);
  EXPECT_EQ(lookup(before, CG).key, lookup(after, CG).key);
  EXPECT_EQ(lookup(before, PG).key, lookup(after, PG).key);
  EXPECT_EQ(changed.stats("compile").executedNodes, (std::vector{F}));
  EXPECT_EQ(changed.stats("run_test").executions, 2u);

  auto broken = store.begin();
  broken.put(makeFunction(F, unary, Array{"add", x, 3}));
  Engine incorrect(store, broken.preview());
  auto failures = run(incorrect);
  EXPECT_FALSE(failures.ok());
  EXPECT_EQ(lookup(failures, CF).status, Status::Disproven);
  EXPECT_EQ(lookup(failures, CG).status, Status::Unsupported);
  EXPECT_NE(lookup(failures, PG).status, Status::Proven);

  auto weaken = store.begin();
  weaken.put(makeContract(CF, F, true, true));
  EXPECT_THROW(authorize(weaken.base(), weaken.preview(), Access::Implementation), Error);
  Engine loose(store, weaken.preview());
  auto abstract = run(loose);
  ASSERT_FALSE(abstract.ok());
  auto &weak = lookup(abstract, CG);
  EXPECT_EQ(weak.status, Status::Unknown);
  EXPECT_TRUE(weak.details.at("counterexample").at("abstract").boolean());
  EXPECT_FALSE(weak.details.at("counterexample").at("canonical").boolean());
  EXPECT_FALSE(weak.reusable);
}

Node projection(NodeID id, NodeID subject, Value pre, Value post,
                std::vector<NodeID> sources) {
  auto fields = makeContract(id, subject, pre, post, std::move(sources)).payload.object();
  fields["projection"] = "graphc.guarantee/1";
  return contractNode(id, std::move(fields));
}

TEST(Contracts, ReproveOnlyTheAffectedGuaranteeBeforeReusingTheCaller) {
  Store store(":memory:");
  auto tx = store.begin();
  const auto guarantee = NodeID::named("nonnegative");
  const Value positive = Array{"ge", result, 0}, identity = Array{"eq", result, x};
  const Value pre = Array{"ge", x, 0};
  tx.put(makeFunction(F, unary, x));
  tx.put(makeContract(CF, F, true, identity));
  tx.put(projection(guarantee, F, pre, positive, {CF}));
  tx.put(makeFunction(G, unary, Array{"call", F.str(), x}));
  tx.put(makeContract(CG, G, pre, positive, {guarantee}));
  tx.put(makeProof(PG, CG));
  auto run = [](Engine &engine) {
    registerVerification(engine, Target::native(), runner);
    return verify(engine, Policy::Critical);
  };
  Engine cold(store, tx.commit());
  auto before = run(cold);
  ASSERT_TRUE(before.ok());
  EXPECT_EQ(lookup(before, guarantee).details.at("depth_bound"), Value(1));
  EXPECT_EQ(lookup(before, CG).details.at("depth_bound"), Value(2));

  auto edit = store.begin();
  edit.put(makeContract(CF, F, true, Array{"and", identity, Array{"le", result, x}}));
  auto view = edit.commit();
  Engine warm(store, view), fresh(store, view, CacheMode::Disabled);
  auto after = run(warm);
  auto oracle = run(fresh);
  ASSERT_TRUE(after.ok() && oracle.ok());
  EXPECT_EQ(warm.stats("verify_contract").executions, 2u);
  EXPECT_EQ(fresh.stats("verify_contract").reused, 0u);
  EXPECT_GE(fresh.stats("verify_contract").executions, 3u);
  EXPECT_EQ(warm.stats("verify_proof").executions, 0u);
  EXPECT_NE(lookup(before, guarantee).key, lookup(after, guarantee).key);
  EXPECT_EQ(lookup(before, guarantee).output, lookup(after, guarantee).output);
  for (auto id : {CG, PG}) {
    EXPECT_EQ(lookup(before, id).key, lookup(after, id).key);
    EXPECT_EQ(lookup(after, id).value(), lookup(oracle, id).value());
  }

  for (bool restricted : {false, true}) {
    auto tx = store.begin();
    if (restricted)
      tx.put(makeContract(CF, F, Array{"gt", x, 0}, identity));
    else
      tx.put(makeContract(CF, F, true, true));
    for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
      Engine engine(store, tx.preview(), mode);
      auto report = run(engine);
      EXPECT_FALSE(report.ok());
      auto &attempt = lookup(report, guarantee);
      EXPECT_EQ(attempt.status, Status::Unknown);
      EXPECT_TRUE(attempt.details.at("counterexample").at("abstract").boolean());
      if (restricted) {
        EXPECT_EQ(attempt.details.at("counterexample").at("location").at("field"),
                  Value("projection"));
      }
      EXPECT_EQ(lookup(report, CG).status, Status::Unsupported);
      EXPECT_NE(lookup(report, PG).status, Status::Proven);
    }
  }
  auto broken = store.begin();
  broken.put(makeFunction(F, unary, -1));
  Engine invalid(store, broken.preview());
  auto failed = run(invalid);
  EXPECT_EQ(lookup(failed, CF).status, Status::Disproven);
  EXPECT_EQ(lookup(failed, guarantee).status, Status::Unsupported);
  EXPECT_EQ(lookup(failed, CG).status, Status::Unsupported);
}

TEST(Contracts, ProjectionChecksEverySourceAndCoversTheRequestedDomain) {
  Store store(":memory:");
  auto tx = store.begin();
  auto other = NodeID::named("negative"), law = NodeID::named("projection");
  auto same = Array{"eq", result, x};
  tx.put(makeFunction(F, unary, x));
  tx.put(makeFunction(G, unary, x));
  tx.put(makeContract(CF, F, Array{"ge", x, 0}, same));
  tx.put(makeContract(other, F, Array{"lt", x, 0}, same));
  tx.put(makeContract(CG, G, true, same));
  auto establish = [&](std::vector<NodeID> via) {
    tx.put(projection(law, F, true, same, std::move(via)));
    Engine e(store, tx.preview());
    registerVerification(e, Target::native(), runner);
    return checkObligation(e, law).status;
  };
  EXPECT_EQ(establish({CF, other}), Status::Proven);
  EXPECT_EQ(establish({CF}), Status::Unknown);
  EXPECT_EQ(establish({CG}), Status::Unsupported);
  EXPECT_EQ(establish({law}), Status::Unsupported);
  EXPECT_THROW(projection(law, F, true, same, {}), Error);
  auto bad = makeContract(law, F, true, same, {CF}).payload.object();
  bad["projection"] = "graphc.guarantee/1";
  bad["invariant"] = true;
  EXPECT_THROW(contractNode(law, bad), Error);
}

TEST(Contracts, CallPreconditionsAreObligationsEvenWithRestrictivePostconditions) {
  Store store(":memory:");
  auto tx = store.begin();
  auto nonzero = Array{"ne", x, 0};
  auto identity = Array{"eq", result, x};
  tx.put(makeFunction(F, unary, x));
  tx.put(makeContract(CF, F, nonzero, identity));
  tx.put(makeFunction(G, unary, Array{"call", F.str(), x}));
  tx.put(makeContract(CG, G, true, identity, {CF}));
  Engine e(store, tx.preview());
  registerVerification(e, Target::native(), runner);
  auto report = verify(e);
  ASSERT_FALSE(report.ok());
  EXPECT_EQ(lookup(report, CG).details.at("counterexample").at("reason").string(),
            "callee_precondition");
  tx.put(makeFunction(G, unary, Array{"if", nonzero, Array{"call", F.str(), x}, 0}));
  Engine guarded(store, tx.preview());
  registerVerification(guarded, Target::native(), runner);
  EXPECT_TRUE(verify(guarded, Policy::Critical).ok());
}

TEST(Contracts, RecursiveAssumptionsNeverJustifyThemselves) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, Array{"call", G.str(), x}));
  tx.put(makeFunction(G, unary, Array{"call", F.str(), x}));
  tx.put(makeContract(CF, F, true, true, {CG}));
  tx.put(makeContract(CG, G, true, true, {CF}));
  Engine e(store, tx.preview());
  registerVerification(e, Target::native(), runner);
  auto report = verify(e, Policy::Critical);
  EXPECT_FALSE(report.ok());
  EXPECT_EQ(lookup(report, CF).status, Status::Unsupported);
  EXPECT_EQ(lookup(report, CG).status, Status::Unsupported);
  EXPECT_EQ(e.events("solver_check"), 0u);
}

TEST(Contracts, SolverAndNativeAgreeOnSignedOperationsAndBoundaryValues) {
  Store store(":memory:");
  auto tx = store.begin();
  Array expressions{Array{"sub", 0, x},
                    Array{"mul", x, -7},
                    Array{"rem", x, -3},
                    Array{"div", x, -3},
                    Array{"if", Array{"lt", x, 0}, x, 0},
                    Array{"if", Array{"and", Array{"ge", x, 0}, Array{"ne", x, 4}}, 1, -1}};
  for (const auto &expr : expressions) {
    tx.put(makeFunction(F, unary, expr));
    for (int64_t n : std::array<int64_t, 4>{INT64_MIN, -5, 0, INT64_MAX}) {
      tx.put(makeContract(CF, F, Array{"eq", x, n}, false));
      Engine e(store, tx.preview());
      registerVerification(e, Target::native(), runner);
      auto report = verify(e);
      const auto &ev = lookup(report, CF);
      ASSERT_EQ(ev.status, Status::Disproven);
      const auto &witness = ev.details.at("counterexample");
      EXPECT_EQ(witness.at("args"), Value(Array{n}));
      EXPECT_EQ(runner.execute(e, F, {n}), witness.at("actual"));
    }
  }
}

TEST(Contracts, ReorderedLaneSumFitsTheBudgetAndStillChecksEveryOperand) {
  // The standard library's four-lane sum has a different reduction tree
  // on each target. Compare modular additions at their actual lane width.
  Store store(":memory:");
  auto tx = store.begin();
  Signature lanes{{Type::array(Type::I32, 4)}, Type::I32};
  auto at = [](int index) -> Value { return Array{"at", x, index}; };
  auto add = [](Value a, Value b) -> Value { return Array{"add", a, b}; };
  auto pairwise = [&](int last) { return add(add(at(0), at(2)), add(at(1), at(last))); };
  auto expected = add(add(add(at(0), at(1)), at(2)), at(3));
  tx.put(makeFunction(F, lanes, pairwise(3)));
  tx.put(makeContract(CF, F, true, Array{"eq", result, expected}));
  auto snapshot = tx.commit();
  auto check = [&](CacheMode mode, bool warm, SolverOptions budget) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(), runner, budget);
    auto evidence = verify(engine, Policy::Critical).evidence.at(0);
    EXPECT_EQ(evidence.status, Status::Proven);
    EXPECT_TRUE(evidence.reusable);
    EXPECT_EQ(engine.events("solver_check"), warm ? 0u : 1u);
    return evidence.value();
  };
  constexpr SolverOptions small{.resourceLimit = 10'000};
  auto first = check(CacheMode::Persistent, false, small);
  EXPECT_EQ(check(CacheMode::Persistent, true, small), first);
  EXPECT_EQ(check(CacheMode::Disabled, false, small), first);

  // Use the ordinary verification budget for concrete witness selection.
  auto normal = check(CacheMode::Persistent, false, {});
  EXPECT_NE(normal.at("key"), first.at("key"));
  auto changed = store.begin();
  changed.put(makeFunction(F, lanes, pairwise(2)));
  Engine engine(store, changed.preview());
  registerVerification(engine, Target::native(), runner);
  auto evidence = verify(engine, Policy::Critical).evidence.at(0);
  ASSERT_EQ(evidence.status, Status::Disproven);
  EXPECT_NE(evidence.value().at("key"), normal.at("key"));
  auto &example = evidence.details.at("counterexample");
  EXPECT_EQ(runner.execute(engine, F, example.at("args").array()), example.at("actual"));
}

TEST(Contracts, SolverResourceExhaustionIsNotSuccess) {
  auto evidence =
      establish(Array{"mul", x, x}, true, Array{"gt", result, 10}, unary, {1000, 1});
  EXPECT_TRUE(evidence.status == Status::Unknown || evidence.status == Status::Timeout);
  EXPECT_FALSE(evidence.reusable);
}
} // namespace
} // namespace graphc::test
