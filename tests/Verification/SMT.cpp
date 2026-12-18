#include "graphc/Verification/SMT.h"
#include "../../lib/Verification/SMTPrinter.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
constexpr auto I = Type::I64;
const NodeID F = NodeID::named("smt.fn"), C = NodeID::named("smt.contract");
const Value x = Array{"arg", 0}, r = Array{"result"};
const Signature unary{{I}, I};
// Keep the internal query and independent replay on the same budget,
// including division on instrumented, emulated hosts.
constexpr unsigned ReplayTimeoutMs = 15000;

z3::check_result replay(const std::string &text) {
  z3::context fresh;
  z3::solver solver(fresh);
  solver.set("timeout", ReplayTimeoutMs);
  solver.from_string(text.c_str());
  EXPECT_EQ(solver.assertions().size(), 1u);
  return solver.check();
}

TEST(SMT, AllocationOrderAndNamesOfUnrelatedTermsDoNotLeakIntoScripts) {
  auto generate = [](size_t count) {
    z3::context z;
    std::vector<z3::expr> unrelated;
    for (size_t i = 0; i < count; ++i)
      unrelated.push_back(z.bool_const(("unused_" + std::to_string(i)).c_str()));
    auto n = z.bv_const("arg_0", 64);
    auto twice = n + n;
    auto live = z.bool_val(true) && z.bool_val(true);
    auto violation = z.bool_val(true) &&
                     (z.bool_val(false) || (live && !(twice + twice == n * z.bv_val(4, 64))));
    return detail::script(violation, "QF_BV");
  };
  auto normal = generate(0);
  EXPECT_EQ(generate(257), normal);
  EXPECT_EQ(replay(normal), z3::unsat);
  EXPECT_EQ(normal.find("unused"), std::string::npos);
  z3::context z;
  EXPECT_THROW(detail::script(z.bool_const("bad symbol;"), "QF_BV"), Error);
  EXPECT_THROW(detail::script(z.bool_const("t1"), "QF_BV"), Error);
  EXPECT_THROW(detail::script(z.int_const("integer") > 0, "QF_BV"), Error);
}

void compare(Value body, Value pre, Value post, Status expected, Signature sig = unary) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, sig, std::move(body)));
  tx.put(makeContract(C, F, std::move(pre), std::move(post)));
  Engine engine(store, tx.preview());
  registerVerification(engine, Target::native(), Runner{}, {.timeoutMs = ReplayTimeoutMs});
  auto item = smtObligation(engine, C);
  EXPECT_EQ(item.logic, sig.effects.input ? "QF_AUFBV" : "QF_BV");
  EXPECT_EQ(engine.events("solver_check"), 0u);
  EXPECT_EQ(engine.stats("verify_contract").executions, 0u);
  auto report = verify(engine, Policy::Critical);
  ASSERT_TRUE(report.diagnostics.empty());
  ASSERT_EQ(report.evidence.size(), 1u);
  EXPECT_EQ(report.evidence.front().status, expected);
  EXPECT_EQ(replay(item.domain), expected == Status::Unsupported ? z3::unsat : z3::sat);
  EXPECT_EQ(replay(item.violation), expected == Status::Disproven ? z3::sat : z3::unsat);
}

TEST(SMT, DomainSafetyAndWrappingArithmeticMatchInternalVerdicts) {
  compare(x, false, false, Status::Unsupported);
  compare(Array{"add", x, 1}, true, Array{"gt", r, x}, Status::Disproven);
  compare(Array{"div", 100, x}, true, true, Status::Disproven);
  compare(Array{"rem", INT64_MIN, x}, Array{"ne", x, 0}, true, Status::Disproven);
  compare(Array{"assert", Array{"ge", x, 0}, x}, true, true, Status::Disproven);
  compare(Array{"div", -7, x}, Array{"eq", x, 2}, Array{"eq", r, -3}, Status::Proven);
  compare(Array{"rem", -7, x}, Array{"eq", x, 2}, Array{"eq", r, -1}, Status::Proven);
  compare(x, Array{"ge", Array{"div", 1, x}, 0}, true, Status::Disproven);
  compare(x, true, Array{"le", Array{"div", 100, x}, 100}, Status::Disproven);
  Value masked = Array{"bit_or", Array{"bit_and", x, 0xff}, Array{"bit_xor", x, 42}};
  Value shifted = Array{"ashr", Array{"shl", masked, 64}, 127};
  compare(shifted, true,
          Array{"if", Array{"lt", x, 0}, Array{"eq", r, -1}, Array{"eq", r, 0}},
          Status::Proven);
  Value loop = Array{"fold", 4, 4, 0, Array{"add", Array{"local", 0}, x}};
  compare(loop, true, Array{"eq", r, Array{"mul", x, 4}}, Status::Proven);
}

TEST(SMT, CompositeInputsResultsAndImmutableBytesReplayPrecisely) {
  Type status = Type::enumeration({"idle", "active"});
  Type sequence = Type::array(status, 3);
  Type pair = Type::record({{"valid", Type::Bool}, {"values", sequence}});
  Type result = Type::result(status, Type::Bool);
  Value element = Array{"at", Array{"field", x, "values"}, 1};
  Value ok = Array{"ok", "bool", element};
  Value bad = Array{"error", status.value(), false};
  Value condition = Array{"field", x, "valid"};
  Value body = Array{"if", condition, ok, bad};
  Value post = Array{"if", condition, Array{"eq", Array{"unwrap", r}, element},
                     Array{"not", Array{"unwrap_error", r}}};
  compare(body, true, post, Status::Proven, {{pair}, result});
  compare(body, true, Array{"is_ok", r}, Status::Disproven, {{pair}, result});
  Value nonempty = Array{"gt", Array{"input_length"}, 0};
  Value first = Array{"byte", 0};
  Signature reader{{}, I, {true}};
  compare(first, nonempty, Array{"and", Array{"ge", r, 0}, Array{"le", r, 255}},
          Status::Proven, reader);
  compare(first, nonempty, Array{"lt", r, 255}, Status::Disproven, reader);
  compare(first, true, true, Status::Disproven, reader);
}

TEST(SMT, ProjectionsAreCheckedInOrderWithoutAddingAnExecutionFrame) {
  Store store(":memory:");
  auto tx = store.begin();
  auto G = NodeID::named("smt.g"), D = NodeID::named("smt.d"), P = NodeID::named("smt.p");
  Value domain = Array{"ge", x, 0}, post = Array{"ge", r, 0};
  tx.put(makeFunction(F, unary, x));
  tx.put(makeContract(C, F, true, Array{"eq", x, r}));
  auto fields = makeContract(P, F, domain, post, {C}).payload.object();
  fields["projection"] = "graphc.guarantee/1";
  tx.put(contractNode(P, fields));
  tx.put(makeFunction(G, unary, Array{"call", F.str(), x}));
  tx.put(makeContract(D, G, domain, post, {P}));
  Engine first(store, tx.commit());
  registerVerification(first, Target::native(), Runner{});
  auto plan = smtPlan(first, D);
  ASSERT_EQ(plan.obligations.size(), 3u);
  EXPECT_EQ(plan.depthBound, 2);
  EXPECT_EQ(plan.obligations[0].contract, C);
  EXPECT_EQ(plan.obligations[1].contract, P);
  EXPECT_EQ(plan.obligations[1].summary().at("projection"), Value("graphc.guarantee/1"));
  EXPECT_EQ(plan.obligations[2].contract, D);
  for (auto &item : plan.obligations) {
    EXPECT_EQ(replay(item.domain), z3::sat);
    EXPECT_EQ(replay(item.violation), z3::unsat);
  }
  auto edit = store.begin();
  edit.put(makeContract(C, F, true, true));
  Engine weaker(store, edit.preview());
  registerVerification(weaker, Target::native(), Runner{});
  auto changed = smtPlan(weaker, D);
  EXPECT_EQ(replay(changed.obligations[0].violation), z3::unsat);
  EXPECT_EQ(replay(changed.obligations[1].violation), z3::sat);
  EXPECT_EQ(changed.obligations[2].violation, plan.obligations[2].violation);
  EXPECT_EQ(weaker.events("solver_check"), 0u);
  EXPECT_FALSE(verify(weaker).ok());
}

TEST(SMT, AssumptionsFirstSharedCalleesAndRedGreenTranslation) {
  Store store(":memory:");
  const auto G = NodeID::named("smt.caller"), D = NodeID::named("smt.application"),
             P = NodeID::named("smt.proof");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, Array{"add", x, 1}));
  tx.put(makeFunction(G, unary, Array{"call", F.str(), Array{"call", F.str(), x}}));
  tx.put(makeContract(C, F, true, Array{"eq", r, Array{"add", x, 1}}));
  tx.put(makeContract(D, G, true, Array{"eq", r, Array{"add", x, 2}}, {C}));
  tx.put(makeProof(P, D));
  auto snapshot = tx.commit();
  Engine first(store, snapshot);
  registerVerification(first, Target::native(), Runner{});
  auto plan = smtPlan(first, P);
  ASSERT_EQ(plan.obligations.size(), 2u);
  EXPECT_EQ(plan.depthBound, 2);
  EXPECT_EQ(plan.obligations[0].contract, C);
  EXPECT_EQ(plan.obligations[1].contract, D);
  EXPECT_EQ(plan.obligations[1].assumptions, std::vector<NodeID>{C});
  EXPECT_EQ(first.stats("smt").executions, 2u);
  EXPECT_EQ(first.events("solver_check"), 0u);
  for (auto &item : plan.obligations) {
    EXPECT_EQ(replay(item.domain), z3::sat);
    EXPECT_EQ(replay(item.violation), z3::unsat);
  }
  Engine same(store, snapshot);
  registerVerification(same, Target::native(2), Runner{}, SolverOptions{100, 1500});
  EXPECT_EQ(smtPlan(same).obligations.size(), 2u);
  EXPECT_EQ(same.stats("smt").executions, 0u);
  EXPECT_EQ(same.stats("smt").reused, 2u);

  auto edit = store.begin();
  edit.put(makeFunction(F, unary, x));
  Engine changed(store, edit.preview());
  registerVerification(changed, Target::native(), Runner{});
  auto updated = smtPlan(changed, D);
  EXPECT_EQ(changed.stats("smt").executedNodes, std::vector<NodeID>{C});
  EXPECT_EQ(replay(updated.obligations[0].violation), z3::sat);
  EXPECT_EQ(updated.obligations[1].violation, plan.obligations[1].violation);
  // An unchanged conditional theorem cannot substitute for its failed premise.
  EXPECT_FALSE(verify(changed).ok());
  edit.put(makeContract(C, F, true, Array{"eq", r, x}));
  Engine newSpec(store, edit.preview());
  registerVerification(newSpec, Target::native(), Runner{});
  auto regenerated = smtPlan(newSpec, D);
  EXPECT_EQ(newSpec.stats("smt").executions, 2u);
  EXPECT_EQ(replay(regenerated.obligations[0].violation), z3::unsat);
  EXPECT_EQ(replay(regenerated.obligations[1].violation), z3::sat);
  edit.put(makeFunction(F, unary, Array{"call", G.str(), x}));
  edit.put(makeContract(C, F, true, true, {D}));
  Engine recursive(store, edit.preview());
  registerVerification(recursive, Target::native(), Runner{});
  EXPECT_THROW(smtPlan(recursive, D), Error);
  EXPECT_THROW(smtPlan(recursive, F), Error);
  EXPECT_EQ(recursive.events("solver_check"), 0u);
}
} // namespace
} // namespace graphc::test
