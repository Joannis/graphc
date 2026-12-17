#include "graphc/Verification/Equivalence.h"
#include "graphc/Verification/SMT.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>
#include <z3++.h>

namespace graphc::test {
namespace {
const NodeID Leaf = NodeID::named("cases.leaf"), Root = NodeID::named("cases.root"),
             A = NodeID::named("cases.first"), B = NodeID::named("cases.second"),
             C = NodeID::named("cases.application");
const Signature unary{{Type::I64}, Type::I64};
const Value x = Array{"arg", 0}, r = Array{"result"}, call = Array{"call", Leaf.str(), x};

Value resolve(Engine &engine) {
  registerVerification(engine, Target::native(), Runner{});
  return decode(engine.run("verify_contract", C).bytes);
}

void replay(Engine &engine, z3::check_result expected) {
  auto plan = smtPlan(engine, C);
  for (const auto &item : plan.obligations) {
    z3::context z;
    z3::solver solver(z);
    solver.from_string(item.violation.c_str());
    EXPECT_EQ(solver.check(), item.contract == C ? expected : z3::unsat);
  }
}

TEST(Composition, CaseCoverageAndConditionalPartialPostconditions) {
  Store store(":memory:");
  auto tx = store.begin();
  Value nz = Array{"ne", x, 0}, quotient = Array{"div", 6, Array{"if", nz, 1, 0}};
  Value total = Array{"if", nz, quotient, 7};
  tx.put(makeFunction(Leaf, unary, total));
  tx.put(makeContract(A, Leaf, nz, Array{"eq", r, quotient}));
  tx.put(makeContract(B, Leaf, Array{"eq", x, 0}, Array{"eq", r, 7}));
  tx.put(makeFunction(Root, unary, call));
  tx.put(makeContract(C, Root, true, Array{"eq", r, total}, {B, A}));
  Engine first(store, tx.commit());
  auto proof = resolve(first);
  EXPECT_EQ(proof.at("status"), Value("proven"));
  EXPECT_EQ(proof.at("details").at("depth_bound"), Value(2));
  replay(first, z3::unsat);

  // The missing x == 0 path must survive the other case's division guard.
  auto edit = store.begin();
  edit.put(makeContract(C, Root, true, true, {A}));
  Engine gap(store, edit.preview());
  auto missing = resolve(gap);
  EXPECT_EQ(missing.at("status"), Value("unknown"));
  const auto &example = missing.at("details").at("counterexample");
  EXPECT_EQ(example.at("args"), Value(Array{0}));
  EXPECT_EQ(example.at("reason"), Value("callee_precondition"));
  EXPECT_EQ(example.at("node"), Value(Root.str()));
  replay(gap, z3::sat);
  edit.put(makeContract(C, Root, true, Array{"ne", r, 7}, {A, B}));
  Engine wrong(store, edit.preview());
  EXPECT_EQ(resolve(wrong).at("status"), Value("unknown"));
  replay(wrong, z3::sat);
}

TEST(Composition, OverlapConjoinsAllCasesAndValidatesEveryPremise) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(Leaf, unary, x));
  tx.put(makeContract(A, Leaf, true, Array{"le", r, x}));
  tx.put(makeContract(B, Leaf, true, Array{"ge", r, x}));
  tx.put(makeFunction(Root, unary, call));
  tx.put(makeContract(C, Root, true, Array{"eq", r, x}, {A, B}));
  auto snapshot = tx.commit();
  Engine first(store, snapshot);
  auto proof = resolve(first);
  EXPECT_EQ(proof.at("status"), Value("proven"));
  replay(first, z3::unsat);

  auto edit = store.begin();
  edit.put(makeFunction(Leaf, unary, Array{"add", 0, x}));
  auto after = edit.preview();
  Engine warm(store, after), fresh(store, after, CacheMode::Disabled);
  EXPECT_EQ(resolve(warm), proof);
  EXPECT_EQ(resolve(fresh), proof);
  EXPECT_EQ(warm.stats("verify_contract").executions, 2u);
  EXPECT_EQ(fresh.stats("verify_contract").executions, 3u);
  EXPECT_EQ(warm.events("solver_check"), 2u);
  edit.put(makeContract(B, Leaf, true, Array{"gt", r, x}));
  Engine broken(store, edit.preview()), uncached(store, edit.preview(), CacheMode::Disabled);
  auto result = resolve(broken);
  EXPECT_EQ(result.at("status"), Value("unsupported"));
  EXPECT_EQ(result.at("details").at("obligation"), Value(B.str()));
  EXPECT_EQ(resolve(uncached), result);
  EXPECT_THROW(makeContract(C, Root, true, true, {A, A}), Error);
}

TEST(Composition, RepeatedCallsAreDeterministicButDistinctArgumentsRemainIndependent) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(Leaf, unary, x));
  tx.put(makeContract(A, Leaf, true, true));
  tx.put(makeFunction(Root, unary, Array{"sub", call, call}));
  tx.put(makeContract(C, Root, true, Array{"eq", r, 0}, {A}));
  Engine same(store, tx.preview());
  EXPECT_EQ(resolve(same).at("status"), Value("proven"));
  replay(same, z3::unsat);
  tx.put(makeFunction(Root, unary, Array{"sub", call, Array{"call", Leaf.str(), 0}}));
  Engine different(store, tx.preview());
  EXPECT_EQ(resolve(different).at("status"), Value("unknown"));
  replay(different, z3::sat);
  tx.put(makeContract(C, Root, Array{"eq", x, 0}, Array{"eq", r, 0}, {A}));
  Engine conditional(store, tx.preview());
  EXPECT_EQ(resolve(conditional).at("status"), Value("proven"));
  replay(conditional, z3::unsat);
}

TEST(Composition, RepeatedWriterUsesOneSliceTwiceAndAllOutputGuarantees) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature writer{{Type::I64}, Type::I64, {false, true}};
  Value length = Array{"output_length"};
  Value first = Array{"output_byte", 0}, second = Array{"output_byte", 1};
  tx.put(makeFunction(Leaf, writer, Array{"emit", Array{"bit_and", x, 255}}));
  tx.put(makeContract(A, Leaf, true, Array{"eq", length, 1}));
  tx.put(makeContract(B, Leaf, true, Array{"eq", first, r}));
  tx.put(makeFunction(Root, writer, Array{"let", call, call}));
  Value bytes = Array{"and", Array{"eq", first, second}, Array{"eq", first, r}};
  tx.put(makeContract(C, Root, true, Array{"and", Array{"eq", length, 2}, bytes}, {A, B}));
  Engine engine(store, tx.preview());
  EXPECT_EQ(resolve(engine).at("status"), Value("proven"));
  replay(engine, z3::unsat);
  // Only the length is specified. Equality of the actuals on this path
  // must imply equality of the two returned chunks.
  tx.put(makeFunction(Root, writer, Array{"let", call, Array{"call", Leaf.str(), 7}}));
  tx.put(makeContract(C, Root, Array{"eq", x, 7}, Array{"eq", first, second}, {A}));
  Engine sameInput(store, tx.preview());
  EXPECT_EQ(resolve(sameInput).at("status"), Value("proven"));
  replay(sameInput, z3::unsat);
}

TEST(Composition, UsesIndexedGuaranteeAtBothSelectedElements) {
  Store store(":memory:");
  auto tx = store.begin();
  Value i = Array{"proof_index"}, a = Array{"local", 0};
  Value range = Array{"and", Array{"ge", i, 0}, Array{"lt", i, 2}};
  Value element = Array{"eq", Array{"at", r, i}, Array{"add", x, i}};
  tx.put(makeFunction(Leaf, {{Type::I64}, Type::array(Type::I64, 2)},
                      Array{"array", x, Array{"add", x, 1}}));
  tx.put(makeContract(A, Leaf, true, Array{"if", range, element, true}));
  Value difference = Array{"sub", Array{"at", a, 1}, Array{"at", a, 0}};
  tx.put(makeFunction(Root, unary, Array{"let", call, difference}));
  tx.put(makeContract(C, Root, true, Array{"eq", r, 1}, {A}));
  Engine complete(store, tx.preview());
  EXPECT_EQ(resolve(complete).at("status"), Value("proven"));
  replay(complete, z3::unsat);
  tx.put(makeContract(A, Leaf, true, Array{"if", Array{"eq", i, 0}, element, true}));
  Engine partial(store, tx.preview());
  EXPECT_EQ(resolve(partial).at("status"), Value("unknown"));
  replay(partial, z3::sat);
}

TEST(Composition, OutputIndexIsRelativeToEachCallAndCoverageIsStillRequired) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature writer{{Type::I64}, Type::I64, {false, true}};
  Value i = Array{"proof_index"}, size = Array{"output_length"};
  auto sequence = [&](int start, int count) {
    Value inRange = Array{"and", Array{"ge", i, 0}, Array{"lt", i, count}};
    Value byte = Array{"eq", Array{"output_byte", i}, Array{"add", start, i}};
    return Array{"and", Array{"eq", size, count}, Array{"if", inRange, byte, true}};
  };
  Value bytes = Array{"let", Array{"emit", 21}, Array{"emit", 22}};
  Value body = Array{"let", Array{"emit", 20}, call};
  Value summary = Array{"and", sequence(21, 2), Array{"eq", r, 22}};
  tx.put(makeFunction(Leaf, writer, bytes));
  tx.put(makeContract(A, Leaf, true, summary));
  tx.put(makeFunction(Root, writer, body));
  tx.put(makeContract(C, Root, true, sequence(20, 3), {A}));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  EXPECT_EQ(resolve(engine).at("status"), Value("proven"));
  replay(engine, z3::unsat);
  auto edit = store.begin();
  edit.put(makeFunction(Root, writer, Array{"let", Array{"emit", 20}, bytes}));
  auto after = edit.preview();
  EquivalenceChecker check(store, snapshot, after, {.leftContracts = {A}});
  EXPECT_TRUE(check.compare(Root, Root).proven());
  auto narrow = store.begin();
  narrow.put(makeContract(A, Leaf, Array{"gt", x, 0}, summary));
  EquivalenceChecker gap(store, narrow.preview(), after, {.leftContracts = {A}});
  auto result = gap.compare(Root, Root);
  ASSERT_EQ(result.status, Status::Unknown);
  EXPECT_EQ(result.details.at("counterexample").at("reason"), Value("callee_precondition"));
}
} // namespace
} // namespace graphc::test
