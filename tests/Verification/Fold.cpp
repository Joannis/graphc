#include "../TestStore.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>
#include <limits>

namespace graphc::test {
namespace {

const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("fold"), C = NodeID::named("claim"),
           P = NodeID::named("property");
const Value arg = Array{"arg", 0}, state = Array{"local", 0}, index = Array{"local", 1},
            result = Array{"result"};
const Signature unary{{Type::I64}, Type::I64};

Evidence prove(Store &store, const Value &body, Value pre, Value post) {
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, body));
  tx.put(makeContract(C, F, std::move(pre), std::move(post)));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine);
  if (!report.diagnostics.empty() || report.evidence.size() != 1)
    throw Error("test", "unexpected verification diagnostic");
  return report.evidence[0];
}

TEST(Fold, LexicalSlotsTypeCheckAndRejectMalformedOrOutOfScopeOperations) {
  Store store(":memory:");
  auto tx = store.begin();
  for (auto &expr :
       Array{state, Array{"local", -1}, Array{"let", arg, index},
             Array{"fold", arg, arg, 0, state}, Array{"fold", -1, 0, 0, state},
             Array{"fold", MaxIterations + 1, 0, 0, state}, Array{"fold", 1, 1, true, 0},
             Array{"fold", 1, false, 1, state}, Array{"fold", 1, 1, state, state},
             Array{"fold", 1, 1, 1, Array{"local", 2}}, Array{"bit_or", true, false},
             Array{"shl", 1}, Array{"let", arg}, Array{"local"}}) {
    tx.put(makeFunction(F, unary, expr));
    Engine e(store, tx.preview());
    registerSemantics(e);
    EXPECT_THROW(e.run("type_check", F), Error);
  }
  tx.put(makeFunction(
      F, unary,
      Array{"let", 10,
            Array{"fold", 8, arg, 1,
                  Array{"add", Array{"local", 2}, Array{"add", state, index}}}}));
  Engine engine(store, tx.preview());
  registerCompiler(engine, Target::native());
  EXPECT_NE(engine.run("mlir", F).bytes.find("scf.for"), std::string::npos);
  EXPECT_EQ(runner.execute(engine, F, {0}), Value(1));
  EXPECT_EQ(runner.execute(engine, F, {4}), Value(47));
  EXPECT_EQ(runner.execute(engine, F, {8}), Value(109));
  for (auto count : Array{-1, 9, std::numeric_limits<int64_t>::min()}) {
    try {
      runner.execute(engine, F, {count});
      FAIL();
    } catch (const GuardFailure &failure) {
      EXPECT_EQ(failure.code, "bounds");
      EXPECT_EQ(failure.node, F.str());
    }
  }
}

TEST(Fold, SolverAccountsForBoundsZeroTripsAndStrictGuardOrdering) {
  Store store(":memory:");
  auto domain = Array{"and", Array{"ge", arg, 0}, Array{"le", arg, 8}};
  auto count = Array{"fold", 8, arg, 0, Array{"add", state, 1}};
  EXPECT_EQ(prove(store, count, domain, Array{"eq", result, arg}).status, Status::Proven);
  auto unsafe = prove(store, count, true, true);
  ASSERT_EQ(unsafe.status, Status::Disproven);
  EXPECT_EQ(unsafe.details.at("counterexample").at("reason"), Value("bounds"));
  EXPECT_EQ(unsafe.details.at("counterexample").at("args"), Value(Array{9}));
  auto skip = Array{"fold", 1, 0, 123, Array{"div", 1, 0}};
  EXPECT_EQ(prove(store, skip, true, Array{"eq", result, 123}).status, Status::Proven);
  auto guard = Array{"fold", 4, arg, 0, Array{"assert", Array{"lt", index, 2}, state}};
  auto witness = prove(store, guard, domain, true);
  ASSERT_EQ(witness.status, Status::Disproven);
  EXPECT_EQ(witness.details.at("counterexample").at("reason"), Value("assertion"));
  EXPECT_EQ(witness.details.at("counterexample").at("args"), Value(Array{3}));
  auto first = Array{"fold", 1, 2, Array{"div", 1, 0}, state};
  EXPECT_EQ(prove(store, first, true, true).details.at("counterexample").at("reason"),
            Value("bounds"));
  auto tooLarge = prove(store, Array{"fold", 65, 1, 1, state}, true, true);
  EXPECT_EQ(tooLarge.status, Status::Unsupported);
  EXPECT_FALSE(tooLarge.reusable);
}

TEST(Fold, BitPatternsAreConsistentAcrossNativePropertyAndSMT) {
  constexpr int64_t minimum = std::numeric_limits<int64_t>::min();
  constexpr int64_t maximum = std::numeric_limits<int64_t>::max();
  Store store(":memory:");
  for (auto &example :
       Array{Array{Array{"shl", 1, -1}, minimum}, Array{Array{"lshr", -1, 1}, maximum},
             Array{Array{"ashr", -4, 65}, -2}, Array{Array{"shl", 42, 64}, 42},
             Array{Array{"bit_or", minimum, maximum}, -1},
             Array{Array{"bit_xor", -1, maximum}, minimum},
             Array{Array{"bit_and", -2, 7}, 6}}) {
    auto &body = example.array()[0];
    auto &expected = example.array()[1];
    EXPECT_EQ(prove(store, body, true, Array{"eq", result, expected}).status, Status::Proven);
    auto tx = store.begin();
    tx.put(makePropertyTest(P, F, 22, 12, Array{"eq", body, result}));
    Engine e(store, tx.preview());
    registerVerification(e, Target::native(2), runner);
    EXPECT_TRUE(verify(e).ok());
    EXPECT_EQ(runner.execute(e, F, {0}), expected);
  }
  auto mask = Array{"bit_and", arg, 7};
  auto recurrence = Array{"fold", 7, mask, arg, Array{"bit_xor", state, index}};
  auto predicate = Array{"let", recurrence, Array{"eq", result, state}};
  EXPECT_EQ(prove(store, recurrence, true, predicate).status, Status::Proven);
  auto tx = store.begin();
  tx.put(makePropertyTest(P, F, 123, 256, predicate));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  EXPECT_TRUE(verify(engine).ok());
  EXPECT_EQ(engine.events("test_case"), 256u);
}

TEST(Fold, AssertionProtectionIncludesBoundValuesAndLoopReachability) {
  auto guard = Array{"assert", Array{"gt", state, 0}, state};
  auto check = [&](Value a, Value b) {
    Store store(":memory:");
    auto tx = store.begin();
    tx.put(makeFunction(F, unary, std::move(a)));
    auto prior = tx.commit();
    auto edit = store.begin();
    edit.put(makeFunction(F, unary, std::move(b)));
    EXPECT_THROW(authorize(prior, edit.preview(), Access::Implementation), Error);
    EXPECT_NO_THROW(authorize(prior, edit.preview(), Access::Specification));
  };
  check(Array{"let", arg, guard}, Array{"let", 1, guard});
  check(Array{"fold", 5, arg, 1, guard}, Array{"fold", 5, 0, 1, guard});
  check(Array{"fold", 5, arg, 1, guard}, Array{"fold", 5, arg, 42, guard});
}
} // namespace
} // namespace graphc::test
