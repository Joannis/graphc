#include "graphc/Verification/SMT.h"
#include <gtest/gtest.h>
#include <z3++.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("induction.subject"), C = NodeID::named("induction.claim"),
           G = NodeID::named("induction.client"), D = NodeID::named("induction.assumption"),
           T = NodeID::named("induction.test");
const Value n = Array{"arg", 0}, r = Array{"result"}, a = Array{"local", 0},
            k = Array{"local", 1}, size = Array{"output_length"};
const Signature unary{{Type::I64}, Type::I64};
const Value domain = Array{"and", Array{"ge", n, 0}, Array{"le", n, MaxIterations}},
            counting = Array{"fold", MaxIterations, n, 0, Array{"add", a, 1}},
            invariant = Array{"eq", a, k}, exact = Array{"eq", r, n};

Node claim(Value predicate, Value post = exact, Value pre = domain) {
  return makeContract(C, F, std::move(pre), std::move(post), {}, Object{},
                      std::move(predicate));
}

z3::check_result replay(const std::string &text) {
  z3::context fresh;
  z3::solver solver(fresh);
  solver.set("timeout", 3000u);
  solver.from_string(text.c_str());
  EXPECT_EQ(solver.assertions().size(), 1u);
  return solver.check();
}

Evidence check(Value body, Node contract, Signature sig = unary) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, sig, std::move(body)));
  tx.put(std::move(contract));
  Engine engine(store, tx.preview());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine, Policy::Critical);
  if (!report.diagnostics.empty())
    throw Error("test", report.diagnostics.front().at("message").string());
  auto evidence = report.evidence.at(0);
  if (evidence.status != Status::Unsupported) {
    auto item = smtObligation(engine, C);
    EXPECT_EQ(item.statement.hex(), evidence.details.at("statement").string());
    EXPECT_EQ(replay(item.domain), z3::sat);
    EXPECT_EQ(replay(item.violation),
              evidence.status == Status::Proven ? z3::unsat : z3::sat);
  }
  return evidence;
}

Value witness(const Evidence &result, const char *phase, const char *reason) {
  EXPECT_EQ(result.status, Status::Unknown);
  EXPECT_FALSE(result.reusable);
  const auto &detail = result.details.at("counterexample");
  EXPECT_EQ(detail.at("abstract"), Value(true));
  EXPECT_EQ(detail.at("canonical"), Value(false));
  EXPECT_EQ(detail.at("phase"), Value(phase));
  EXPECT_EQ(detail.at("reason"), Value(reason));
  return detail;
}

TEST(Induction, FixedSizeFormulasCoverAllCountsAndLargeNativeExecution) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, counting));
  tx.put(claim(invariant));
  auto snapshot = tx.commit();
  Engine first(store, snapshot);
  registerVerification(first, Target::native(2), runner);
  auto item = smtObligation(first, C);
  EXPECT_EQ(item.logic, "QF_BV");
  EXPECT_LT(item.violation.size(), 8192u);
  EXPECT_NE(item.violation.find("loop_index"), std::string::npos);
  EXPECT_EQ(first.events("solver_check"), 0u);
  EXPECT_EQ(replay(item.violation), z3::unsat);
  auto cold = verify(first, Policy::Critical);
  ASSERT_TRUE(cold.ok());
  EXPECT_EQ(first.events("solver_check"), 2u);
  for (auto trips : Array{0, 1, 65, 1234567, MaxIterations})
    EXPECT_EQ(runner.execute(first, F, {trips}), trips);
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(2), runner);
    auto again = verify(engine, Policy::Critical);
    ASSERT_TRUE(again.ok());
    EXPECT_EQ(again.evidence[0].value(), cold.evidence[0].value());
    EXPECT_EQ(engine.events("solver_check"), mode == CacheMode::Disabled ? 2u : 0u);
    EXPECT_EQ(smtObligation(engine, C).violation, item.violation);
  }
}

TEST(Induction, MaximumCheckpointRemainsReachable) {
  auto wrong = claim(invariant, Array{"lt", r, MaxIterations});
  auto example = witness(check(counting, wrong), "exit", "postcondition");
  EXPECT_EQ(example.at("index"), MaxIterations);
  EXPECT_EQ(example.at("count"), MaxIterations);
}

TEST(Induction, FalseOrPartialPredicatesCannotHideFailedInitiation) {
  auto first = witness(check(counting, claim(false, false)), "initial", "invariant_initial");
  EXPECT_EQ(first.at("node"), Value(C.str()));
  EXPECT_EQ(first.at("location").at("field"), Value("invariant"));
  EXPECT_EQ(first.at("location").at("path"), Value(""));
  auto undefined = Array{"eq", Array{"div", 1, k}, 0};
  auto div = witness(check(counting, claim(undefined)), "initial", "division");
  EXPECT_EQ(div.at("location").at("path"), Value("/1"));
  EXPECT_EQ(div.at("location").at("field"), Value("invariant"));
  auto skip = Array{"fold", MaxIterations, 0, 0, Array{"div", 1, 0}};
  witness(check(skip, claim(false, true, true)), "initial", "invariant_initial");
  EXPECT_EQ(check(skip, claim(invariant, Array{"eq", r, 0}, true)).status, Status::Proven);
  auto bounds = Array{"fold", MaxIterations, -1, Array{"div", 1, 0}, a};
  auto negative = witness(check(bounds, claim(false, true, true)), "initial", "bounds");
  EXPECT_EQ(negative.at("node"), Value(F.str()));
  witness(check(Array{"fold", 2, 3, 0, a}, claim(false, true, true)), "initial", "bounds");
  EXPECT_EQ(check(counting, claim(invariant, exact, false)).status, Status::Unsupported);
}

TEST(Induction, StepGuardsAndPreservationUseThePreStepState) {
  auto bad = Array{"fold", MaxIterations, n, 0, Array{"add", a, 2}};
  auto next = witness(check(bad, claim(invariant)), "step", "invariant_step");
  EXPECT_EQ(next.at("state"), next.at("index"));
  EXPECT_LT(next.at("index").integer(), next.at("count").integer());
  EXPECT_EQ(next.at("location").at("field"), Value("invariant"));
  auto guard = Array{"assert", Array{"lt", k, 100}, Array{"add", a, 1}};
  auto unsafe = Array{"fold", MaxIterations, n, 0, guard};
  auto example = witness(check(unsafe, claim(invariant)), "step", "assertion");
  EXPECT_GE(example.at("index").integer(), 100);
  EXPECT_EQ(example.at("location").at("field"), Value("body"));
  EXPECT_EQ(example.at("location").at("path"), Value("/4"));
  auto partial = Array{"if", Array{"eq", k, 100}, Array{"eq", Array{"div", 0, 0}, 0}, true};
  auto error = witness(check(counting, claim(partial, true)), "step", "division");
  EXPECT_EQ(error.at("index"), Value(99));
  EXPECT_EQ(error.at("location").at("field"), Value("invariant"));
}

TEST(Induction, WeakInvariantYieldsOnlyAnAbstractExitModel) {
  auto example = witness(check(counting, claim(true)), "exit", "postcondition");
  EXPECT_EQ(example.at("state"), example.at("actual"));
  EXPECT_EQ(example.at("index"), example.at("count"));
  EXPECT_NE(example.at("state"), example.at("count"));
  EXPECT_EQ(example.at("location").at("field"), Value("contract.ensures"));
  auto after = Array{"let", counting, Array{"assert", Array{"lt", a, MaxIterations}, a}};
  auto failure = witness(check(after, claim(invariant)), "exit", "assertion");
  EXPECT_EQ(failure.at("index"), Value(MaxIterations));
  EXPECT_EQ(failure.at("location").at("path"), Value("/2"));
}

TEST(Induction, StructuralAccumulatorsAndOrdinaryNestedLoopsAreWellTyped) {
  auto pair = Type::record({{"count", Type::I64}, {"ready", Type::Bool}});
  Value start = Array{"record", Object{{"count", 0}, {"ready", true}}};
  Value initial = Array{"field", a, "count"};
  Value step = Array{"with", a, "count", Array{"add", initial, 1}};
  Value loop = Array{"fold", MaxIterations, n, start, step};
  auto predicate = Array{"and", Array{"field", a, "ready"}, Array{"eq", initial, k}};
  auto post = Array{"eq", r, Array{"record", Object{{"count", n}, {"ready", true}}}};
  EXPECT_EQ(check(loop, claim(predicate, post), {{Type::I64}, pair}).status, Status::Proven);
  auto arbitrary =
      witness(check(loop, claim(true, post), {{Type::I64}, pair}), "exit", "postcondition");
  EXPECT_EQ(arbitrary.at("state"), arbitrary.at("actual"));
  auto flag = Array{"fold", MaxIterations, n, true, a};
  EXPECT_EQ(check(flag, claim(a, r), {{Type::I64}, Type::Bool}).status, Status::Proven);
  auto inner = Array{"fold", 2, 2, a, Array{"add", a, 1}};
  auto outer = Array{"fold", MaxIterations, n, 0, inner};
  EXPECT_EQ(check(outer, claim(Array{"eq", a, Array{"mul", k, 2}},
                               Array{"eq", r, Array{"mul", n, 2}}))
                .status,
            Status::Proven);
  auto large = Array{"fold", MaxIterations, n, 0, counting};
  EXPECT_EQ(check(large, claim(true, true)).status, Status::Unsupported);
  // Executable outer lexical values remain available to the step.
  auto captures =
      Array{"let", 1, Array{"fold", MaxIterations, n, 0, Array{"add", Array{"local", 2}, a}}};
  EXPECT_EQ(check(captures, claim(invariant)).status, Status::Proven);
}

TEST(Induction, OutputCapacityAndByteInvariantsCoverTheEntirePrefix) {
  Signature writer{{Type::I64}, Type::I64, {false, true}};
  Value step = Array{"let", Array{"emit", 42}, Array{"add", Array{"local", 1}, 1}};
  Value loop = Array{"fold", MaxIterations, n, 0, step};
  auto property = [](Value i) {
    return Array{"and", Array{"eq", size, i},
                 Array{"if", Array{"eq", i, 0}, true,
                       Array{"eq", Array{"output_byte", Array{"sub", i, 1}}, 42}}};
  };
  auto prefix = Array{"and", invariant, property(k)};
  auto post = Array{"and", exact, property(n)};
  EXPECT_EQ(check(loop, claim(prefix, post), writer).status, Status::Proven);
  auto missing =
      witness(check(loop, claim(invariant, exact), writer), "step", "output_limit");
  EXPECT_EQ(missing.at("prior_output_length").integer(), int64_t(MaxOutputBytes));
  auto suffix = Array{"let", loop, Array{"emit", 42}};
  auto full = witness(check(suffix, claim(prefix, true), writer), "exit", "output_limit");
  EXPECT_EQ(full.at("count"), Value(MaxIterations));
  // An emission before the loop must count at initiation, too.
  auto before = Array{"let", Array{"emit", 0}, loop};
  witness(check(before, claim(prefix, true), writer), "initial", "invariant_initial");
  auto wrong = Array{"fold", MaxIterations, n, 0,
                     Array{"let", Array{"emit", 41}, Array{"add", Array{"local", 1}, 1}}};
  witness(check(wrong, claim(prefix, post), writer), "step", "invariant_step");
}

TEST(Induction, AmbiguousPlacementAndInvalidPredicatesFailClosed) {
  for (auto body :
       Array{n, Array{"add", counting, counting}, Array{"if", true, counting, 0}}) {
    auto result = check(body, claim(invariant));
    EXPECT_EQ(result.status, Status::Unsupported);
    EXPECT_FALSE(result.reusable);
  }
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, counting));
  for (auto invalid :
       Array{a, r, Array{"local", 2}, Array{"call", F.str(), n}, Array{"assert", true, true},
             Array{"eq", size, k}, Array{"eq", a, true}}) {
    tx.put(claim(invalid));
    Engine e(store, tx.preview());
    registerVerification(e, Target::native(), runner);
    EXPECT_THROW(smtObligation(e, C), Error);
    EXPECT_FALSE(verify(e).ok());
  }
  auto payload = claim(invariant).payload.object();
  EXPECT_EQ(contractNode(C, payload).revision, claim(invariant).revision);
  payload.emplace("unverified", true);
  EXPECT_THROW(contractNode(C, payload), Error);
}

TEST(Induction, AbstractCallPreconditionsAndSharedWriterCapacityAreRequired) {
  Store store(":memory:");
  Signature writer{{Type::I64}, Type::I64, {false, true}};
  auto tx = store.begin();
  tx.put(makeFunction(G, writer, Array{"emit", n}));
  Value valid = Array{"and", Array{"ge", n, 0}, Array{"le", n, 255}};
  Value guarantee = Array{"and", Array{"eq", size, 1}, Array{"eq", r, n}};
  tx.put(makeContract(D, G, valid, guarantee));
  Value prefix = Array{"eq", k, size};
  auto checkCall = [&](Value argument, Value initial) {
    auto loop = Array{"fold", MaxIterations, n, 0, Array{"call", G.str(), argument}};
    tx.put(makeFunction(F, writer, Array{"let", initial, loop}));
    tx.put(makeContract(C, F, domain, true, {D}, Object{}, prefix));
    Engine engine(store, tx.preview());
    registerVerification(engine, Target::native(), runner);
    auto report = verifyTarget(engine, C);
    if (!report.diagnostics.empty())
      throw Error("test", report.diagnostics.front().at("message").string());
    return report.evidence.at(0);
  };
  EXPECT_EQ(checkCall(Array{"bit_and", k, 255}, 0).status, Status::Proven);
  auto unsafe = witness(checkCall(k, 0), "step", "callee_precondition");
  EXPECT_GE(unsafe.at("index").integer(), 256);
  EXPECT_EQ(unsafe.at("location").at("operation"), Value("call"));
  witness(checkCall(42, Array{"emit", 0}), "initial", "invariant_initial");
  // Even a valid callee postcondition cannot authorize a second byte at
  // a checkpoint with capacity for just one.
  Value writes = Array{"add", Array{"call", G.str(), 1}, Array{"call", G.str(), 2}};
  tx.put(makeFunction(F, writer, Array{"fold", MaxIterations, n, Array{"emit", 42}, writes}));
  tx.put(makeContract(C, F, domain, true, {D}, Object{},
                      Array{"eq", size, Array{"add", Array{"mul", k, 2}, 1}}));
  Engine engine(store, tx.preview());
  registerVerification(engine, Target::native(), runner);
  auto report = verifyTarget(engine, C);
  ASSERT_TRUE(report.diagnostics.empty());
  auto full = witness(report.evidence.at(0), "step", "output_limit");
  EXPECT_EQ(full.at("prior_output_length").integer(), int64_t(MaxOutputBytes) - 1);
  EXPECT_EQ(full.at("location").at("path"), Value("/4/2"));
}

TEST(Induction, AnnotationEditsRecheckTheLocalProofAndBlockClientsOnFailure) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, counting));
  tx.put(claim(invariant));
  tx.put(makeFunction(G, unary, Array{"call", F.str(), n}));
  tx.put(makeContract(D, G, domain, exact, {C}));
  tx.put(makeTest(T, G, {1234}, 1234));
  auto run = [](Engine &e) {
    registerVerification(e, Target::native(), runner);
    return verify(e, Policy::Critical);
  };
  auto initial = tx.commit();
  Engine first(store, initial);
  ASSERT_TRUE(run(first).ok());
  auto oldPlan = smtPlan(first, D);
  auto edit = store.begin();
  edit.put(claim(Array{"eq", k, a}));
  EXPECT_THROW(authorize(initial, edit.preview(), Access::Implementation), Error);
  EXPECT_NO_THROW(authorize(initial, edit.preview(), Access::Specification));
  auto changed = edit.commit();
  Engine next(store, changed);
  ASSERT_TRUE(run(next).ok());
  auto newPlan = smtPlan(next, D);
  EXPECT_EQ(next.stats("compile").executions, 0u);
  EXPECT_EQ(next.stats("run_test").executions, 0u);
  EXPECT_EQ(next.stats("verify_contract").executedNodes, (std::vector{C}));
  EXPECT_EQ(next.stats("smt").executedNodes, (std::vector{C}));
  EXPECT_NE(newPlan.obligations[0].revision, oldPlan.obligations[0].revision);
  EXPECT_EQ(newPlan.obligations[0].statement, oldPlan.obligations[0].statement);
  EXPECT_EQ(newPlan.obligations[1].violation, oldPlan.obligations[1].violation);
  auto bad = store.begin();
  bad.put(claim(false));
  auto invalid = bad.preview();
  for (auto mode : {CacheMode::Persistent, CacheMode::Persistent, CacheMode::Disabled}) {
    Engine blocked(store, invalid, mode);
    auto report = run(blocked);
    ASSERT_FALSE(report.ok());
    EXPECT_GT(blocked.events("solver_check"), 0u);
    ASSERT_EQ(report.evidence.size(), 3u);
    for (const auto &item : report.evidence) {
      if (item.obligation == T)
        continue;
      EXPECT_EQ(item.status, item.obligation == C ? Status::Unknown : Status::Unsupported);
      EXPECT_FALSE(item.reusable);
    }
  }
}

} // namespace
} // namespace graphc::test
