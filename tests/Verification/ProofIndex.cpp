#include "graphc/Verification/SMT.h"
#include <gtest/gtest.h>
#include <z3++.h>

namespace graphc::test {
namespace {

const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("prefix"), G = NodeID::named("consumer"),
           C = NodeID::named("prefix.property"), D = NodeID::named("consumer.property"),
           T = NodeID::named("tests");
const Signature transform{{}, Type::I64, {true, true}};
const Signature pure{{}, Type::I64};
const Value i = Array{"proof_index"}, k = Array{"local", 1}, length = Array{"input_length"},
            written = Array{"output_length"}, result = Array{"result"};
Value eq(Value a, Value b) { return Array{"eq", std::move(a), std::move(b)}; }
Value prefix(Value count) {
  Value present = Array{"and", Array{"ge", i, 0}, Array{"lt", i, count}};
  Value exact = eq(Array{"output_byte", i}, Array{"byte", i});
  return Array{"and", eq(written, count), Array{"if", present, exact, true}};
}
Node echo(Value byte = Array{"byte", k}) {
  return makeFunction(F, transform,
                      Array{"fold", MaxIterations, length, 0, Array{"emit", byte}});
}
void replay(const std::string &text, z3::check_result expected) {
  z3::context fresh;
  z3::solver solver(fresh);
  solver.set("timeout", 10000u);
  solver.from_string(text.c_str());
  EXPECT_EQ(solver.check(), expected);
}
void configure(Engine &engine, SolverOptions opts = {}) {
  registerVerification(engine, Target::native(), runner, opts);
}

TEST(ProofIndex, RejectInvalidScopes) {
  auto same = eq(i, i);
  EXPECT_EQ(checkPostcondition(same, pure).inputs.at(0).op, Op::ProofIndex);
  EXPECT_THROW(checkPostcondition(eq(Array{"proof_index", 0}, 1), pure), Error);
  EXPECT_THROW(checkPredicate(same, pure, false), Error);
  EXPECT_THROW(checkPredicate(same, pure, true, "contract.ensures"), Error);
  auto test = makePropertyTest(T, F, 7, 5, same);
  EXPECT_THROW(checkTest(T, test.payload, pure), Error);
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, pure, i));
  Engine runtime(store, tx.preview());
  configure(runtime);
  EXPECT_THROW(runtime.run("compile", F), Error);
  tx.put(makeFunction(F, pure, 0));
  tx.put(makeContract(C, F, same, true));
  Engine invalid(store, tx.preview());
  configure(invalid);
  EXPECT_FALSE(verify(invalid).ok());
  EXPECT_EQ(invalid.events("solver_check"), 0u);
  EXPECT_THROW(smtObligation(invalid, C), Error);
}

TEST(ProofIndex, CanonicalSignedWitness) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, {{Type::I64}, Type::I64}, Array{"arg", 0}));
  // Fail for (0, -1) and (1, 0). Pick the smallest executable input before
  // selecting the unsigned bit pattern of the proof-only index.
  auto mismatch = Array{"or", Array{"and", eq(result, 0), eq(i, -1)},
                        Array{"and", eq(result, 1), eq(i, 0)}};
  tx.put(makeContract(C, F, true, Array{"not", mismatch}));
  auto snapshot = tx.commit();
  std::optional<Value> first;
  for (auto mode : {CacheMode::Persistent, CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, snapshot, mode);
    configure(engine);
    auto report = verify(engine);
    ASSERT_EQ(report.evidence.size(), 1u);
    auto &proof = report.evidence.front();
    EXPECT_EQ(proof.status, Status::Disproven);
    auto &example = proof.details.at("counterexample");
    EXPECT_EQ(example.at("args"), Array{0});
    EXPECT_EQ(example.at("actual"), 0);
    EXPECT_EQ(example.at("proof_index"), -1);
    EXPECT_TRUE(example.at("canonical").boolean());
    EXPECT_FALSE(example.at("abstract").boolean());
    EXPECT_EQ(engine.events("solver_check") == 0,
              first.has_value() && mode == CacheMode::Persistent);
    if (first) {
      EXPECT_EQ(*first, proof.value());
    } else {
      first = proof.value();
      auto scripts = smtObligation(engine, C);
      EXPECT_EQ(scripts.domain.find("proof_index"), std::string::npos);
      EXPECT_NE(scripts.violation.find("(declare-fun proof_index () (_ BitVec 64))"),
                std::string::npos);
      replay(scripts.violation, z3::sat);
    }
  }
}

TEST(ProofIndex, ByteAndGuardWitnesses) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, transform, Array{"emit", 65}));
  Value selected = Array{"if", eq(i, 0), eq(Array{"output_byte", i}, Array{"byte", i}), true};
  tx.put(makeContract(C, F, Array{"gt", length, 0}, selected));
  Engine engine(store, tx.preview());
  configure(engine);
  auto report = verify(engine);
  ASSERT_EQ(report.evidence.size(), 1u);
  const auto &proof = report.evidence.front();
  EXPECT_EQ(proof.status, Status::Disproven);
  auto &example = proof.details.at("counterexample");
  EXPECT_EQ(example.at("input"), Input(std::string(1, '\0')).value());
  EXPECT_EQ(example.at("output"), "A");
  EXPECT_EQ(example.at("proof_index"), 0);
  tx.put(makeContract(C, F, true, eq(Array{"output_byte", i}, 65)));
  Engine invalid(store, tx.preview());
  configure(invalid);
  auto failed = verify(invalid);
  auto cause = failed.evidence.at(0).details.at("counterexample");
  EXPECT_EQ(cause.at("reason"), "bounds");
  EXPECT_EQ(cause.at("proof_index"), 1);
  EXPECT_EQ(cause.at("location").at("path"), "/1");
}

TEST(ProofIndex, ComposeEcho) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(echo());
  tx.put(makeContract(C, F, true, prefix(length), {}, Object{}, prefix(k)));
  tx.put(makeFunction(G, transform, Array{"call", F.str()}));
  tx.put(makeContract(D, G, true, prefix(length), {C}));
  auto snapshot = tx.commit();
  Engine cold(store, snapshot);
  configure(cold);
  auto report = verify(cold, Policy::Critical);
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(cold.events("solver_check"), 3u);
  auto closure = smtPlan(cold, D);
  ASSERT_EQ(closure.obligations.size(), 2u);
  for (auto &item : closure.obligations) {
    EXPECT_NE(item.violation.find("proof_index"), std::string::npos);
    replay(item.domain, z3::sat);
    replay(item.violation, z3::unsat);
  }
  Input input(std::string("abc\0\xff", 5));
  std::string output;
  EXPECT_EQ(runner.execute(cold, G, {}, nullptr, &input, &output), 255);
  EXPECT_EQ(output, input.bytes());
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine again(store, store.head(), mode);
    configure(again);
    auto checks = verify(again, Policy::Critical);
    ASSERT_TRUE(checks.ok());
    // Disabled mode also rechecks both cases of the callee on demand.
    EXPECT_EQ(again.events("solver_check"), mode == CacheMode::Persistent ? 0u : 5u);
    ASSERT_EQ(checks.evidence.size(), 2u);
    for (size_t j = 0; j < 2; ++j)
      EXPECT_EQ(checks.evidence[j].value(), report.evidence[j].value());
  }
  Engine small(store, store.head());
  configure(small, {3000, 1});
  auto exhausted = verifyTarget(small, C);
  EXPECT_FALSE(exhausted.ok());
  EXPECT_TRUE(exhausted.evidence.at(0).status == Status::Unknown ||
              exhausted.evidence.at(0).status == Status::Timeout);
  EXPECT_EQ(exhausted.evidence.at(0).details.at("solver"), Value("unknown"));
  EXPECT_FALSE(exhausted.evidence.at(0).reusable);
  // The scarce budget may trigger one simplified retry, never an unbounded search.
  EXPECT_GT(small.events("solver_check"), 0u);
  EXPECT_LE(small.events("solver_check"), 2u);
}

TEST(ProofIndex, BothCasesRequired) {
  Store store(":memory:");
  auto tx = store.begin();
  auto check = [&](Value invariant, Value post, Value phase, int64_t key) {
    tx.put(makeContract(C, F, true, post, {}, Object{}, invariant));
    Engine e(store, tx.preview());
    configure(e);
    auto evidence = verify(e).evidence.at(0);
    EXPECT_EQ(evidence.status, Status::Unknown);
    EXPECT_EQ(evidence.details.at("solver"), Value("sat"));
    EXPECT_FALSE(evidence.reusable);
    auto &point = evidence.details.at("counterexample");
    EXPECT_TRUE(point.at("abstract").boolean());
    EXPECT_EQ(point.at("phase"), phase);
    EXPECT_EQ(point.at("proof_index"), key);
    replay(smtObligation(e, C).violation, z3::sat);
    return point;
  };
  // Only a new byte at index 12345 violates preservation.
  Value byte = Array{"byte", k};
  tx.put(echo(Array{"if", eq(k, 12345), Array{"bit_xor", byte, 1}, byte}));
  auto step = check(prefix(k), prefix(length), "step", 12345);
  EXPECT_EQ(step.at("index"), 12345);
  EXPECT_EQ(step.at("prior_output_length"), 12345);
  EXPECT_EQ(step.at("reason"), "invariant_step");
  // The equal case is always safe. Only an old byte at exit fails.
  tx.put(echo());
  auto wrong = Array{"not", Array{"and", eq(i, 0), eq(length, 2)}};
  auto exit = check(prefix(k), wrong, "exit", 0);
  EXPECT_EQ(exit.at("index"), 2);
  EXPECT_EQ(exit.at("reason"), "postcondition");
  // The hypothetical checkpoint cannot obscure initiation.
  auto bad = Array{"and", prefix(k), Array{"ne", i, -4}};
  EXPECT_EQ(check(bad, true, "initial", -4).at("reason"), "invariant_initial");
}

} // namespace
} // namespace graphc::test
