#include "../../lib/Verification/Sampling.h"
#include "graphc/API/JSON.h"
#include "graphc/Verification/SMT.h"
#include <gtest/gtest.h>
#include <limits>
#include <tuple>
#include <z3++.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("values.function"), C = NodeID::named("values.contract"),
           P = NodeID::named("values.property"), U = NodeID::named("values.unit");
const Value x = Array{"arg", 0}, y = Array{"arg", 1}, result = Array{"result"};
constexpr unsigned timeout = 15000;

Value literal(Type type, Value value) {
  return Array{"literal", type.value(), std::move(value)};
}
Value cast(Type type, Value value) { return Array{"cast", type.value(), std::move(value)}; }
Value eq(Value a, Value b) { return Array{"eq", std::move(a), std::move(b)}; }

void replay(Engine &engine, z3::check_result expected, std::string_view logic) {
  auto scripts = smtObligation(engine, C);
  EXPECT_EQ(scripts.logic, logic);
  auto solve = [](const std::string &text) {
    z3::context fresh;
    z3::solver solver(fresh);
    solver.set("timeout", timeout);
    solver.from_string(text.c_str());
    EXPECT_EQ(solver.assertions().size(), 1u);
    return solver.check();
  };
  EXPECT_EQ(solve(scripts.domain), z3::sat);
  EXPECT_EQ(solve(scripts.violation), expected);
}

void total(const Signature &sig, Value body, Value post, std::string_view logic = "QF_BV") {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, sig, body));
  tx.put(makeContract(C, F, true, post));
  tx.put(makePropertyTest(P, F, -37, 64, post));
  auto snapshot = tx.commit();
  auto run = [&](Engine &engine) {
    registerVerification(engine, Target::native(2), runner, {.timeoutMs = timeout});
    auto report = verify(engine);
    EXPECT_TRUE(report.ok()) << json(report.value(engine, true));
    Array values;
    for (auto &entry : report.evidence)
      values.push_back(entry.value());
    return values;
  };
  Engine cold(store, snapshot);
  auto evidence = run(cold);
  EXPECT_EQ(cold.events("test_case"), 64u);
  replay(cold, z3::unsat, logic);
  Engine warm(store, snapshot), fresh(store, snapshot, CacheMode::Disabled);
  EXPECT_EQ(run(warm), evidence);
  EXPECT_EQ(warm.events("test_case"), 0u);
  EXPECT_EQ(warm.events("solver_check"), 0u);
  EXPECT_EQ(run(fresh), evidence);
  EXPECT_EQ(fresh.events("test_case"), 64u);
  EXPECT_EQ(smtObligation(warm, C).violation, smtObligation(fresh, C).violation);
}

TEST(ExtendedValues, DynamicLengthsCanonicalPaddingAndNestedElementFrames) {
  auto item = Type::record({{"count", Type::U16}, {"ready", Type::Bool}});
  auto vector = Type::vector(item, 3);
  Value length = Array{"length", x};
  Value room = Array{"lt", length, Array{"capacity", x}};
  Value suffix = Array{"vector", item.value(), 4, y};
  Value body = Array{"if", room, Array{"concat", x, suffix}, x};
  Value expected = Array{"if", room, Array{"append", x, y}, x};
  Value prefix = Array{"slice", result, 0, length};
  Value last = Array{"if", room, eq(Array{"at", result, length}, y), true};
  total({{vector, item}, vector}, body,
        Array{"and", eq(result, expected), Array{"and", eq(prefix, x), last}});
}

TEST(ExtendedValues, FullWidthIdentityWriteStillChecksTheReadBeforeTheWrite) {
  Store store(":memory:");
  auto tx = store.begin();
  auto vector = Type::vector(Type::I64, MaxSlots - 2);
  Value body = Array{"put", x, y, Array{"at", x, y}};
  Value valid = Array{"and", Array{"ge", y, 0}, Array{"lt", y, Array{"length", x}}};
  Value empty = Array{"and", eq(x, literal(vector, Array{})), eq(y, 0)};
  auto invalid = NodeID::named("values.empty");
  tx.put(makeFunction(F, {{vector, Type::I64}, vector}, body));
  tx.put(makeContract(C, F, valid, eq(result, x)));
  tx.put(makeContract(invalid, F, empty, true));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner, {.timeoutMs = timeout});
  auto law = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(law.at("status"), Value("proven")) << json(law);
  replay(engine, z3::unsat, "QF_BV");
  auto failure = decode(engine.run("verify_contract", invalid).bytes);
  ASSERT_EQ(failure.at("status"), Value("disproven")) << json(failure);
  auto &example = failure.at("details").at("counterexample");
  EXPECT_EQ(example.at("reason"), Value("bounds"));
  EXPECT_EQ(example.at("location").at("operation"), Value("at"));
}

TEST(ExtendedValues, StringOperationsUseScalarsAndRespectEmptySlices) {
  auto text = Type::string(4);
  Value length = Array{"length", x};
  Value empty = eq(length, 0);
  Value body = Array{"if", empty, Array{"append", x, 0x1f680}, Array{"put", x, 0, 0x1f680}};
  Value tail = Array{"if", empty, x, Array{"slice", x, 1, Array{"sub", length, 1}}};
  Value expected = Array{"concat", Array{"string", 4, 0x1f680}, tail};
  Value end = Array{"slice", x, length, 0};
  total({{text}, text}, body,
        Array{"and", eq(result, expected), eq(end, Array{"string", 4})});
}

TEST(ExtendedValues, MaskedShiftsWrapAtDeclaredWidthAndUnsignedComparisonUsesHighBit) {
  for (Type type : {Type::I8, Type::U8}) {
    SCOPED_TRACE(name(type));
    auto amount = literal(type, 9);
    Value body = Array{"array", Array{"lshr", x, amount}, Array{"ashr", x, amount},
                       Array{"shl", x, amount}, Array{"add", x, literal(type, 1)}};
    auto widen = [&](Type intermediate) { return cast(Type::I64, cast(intermediate, x)); };
    Value expected = Array{"array", cast(type, Array{"lshr", widen(Type::U8), 1}),
                           cast(type, Array{"ashr", widen(Type::I8), 1}),
                           cast(type, Array{"mul", widen(type), 2}),
                           cast(type, Array{"add", widen(type), 1})};
    total({{type}, Type::array(type, 4)}, body, eq(result, expected));
  }
  auto high = literal(Type::U64, uint64_t{1} << 63);
  auto body = Array{"array", Array{"div", x, high}, Array{"rem", x, high}};
  Value quotient =
      Array{"if", Array{"ge", x, high}, literal(Type::U64, 1), literal(Type::U64, 0)};
  Value remainder = Array{"bit_and", x, literal(Type::U64, INT64_MAX)};
  total({{Type::U64}, Type::array(Type::U64, 2)}, body,
        eq(result, Array{"array", quotient, remainder}));
}

TEST(ExtendedValues, FiniteFloatingPointAndTypedExpectedValues) {
  auto zero = literal(Type::F32, 0);
  Value ordered =
      Array{"or", eq(x, zero), Array{"or", Array{"lt", x, zero}, Array{"gt", x, zero}}};
  total({{Type::F32}, Type::F32}, Array{"mul", x, zero},
        Array{"and", eq(result, zero), ordered}, "QF_BVFP");
  auto roundTrip = cast(Type::U8, cast(Type::F32, x));
  total({{Type::U8}, Type::U8}, roundTrip, eq(result, x), "QF_BVFP");
  Store store(":memory:");
  auto tx = store.begin();
  // One unit above an f32 rounding midpoint. Passing through binary64 first
  // would turn this into a tie and round in the opposite direction.
  constexpr auto wide = (uint64_t{1} << 63) + (uint64_t{1} << 39) + 1;
  Value body = Array{"array", literal(Type::F32, 1), cast(Type::F32, 0.1),
                     cast(Type::F32, literal(Type::U64, wide))};
  tx.put(makeFunction(F, {{}, Type::array(Type::F32, 3)}, body));
  tx.put(makeTest(U, F, {}, Array{1, 0.1, wide}));
  tx.put(makePropertyTest(P, F, 0, 1, eq(result, body)));
  tx.put(makeContract(C, F, true,
                      eq(Array{"at", result, 2}, literal(Type::F32, 0x1.000002p63))));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine);
  EXPECT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, z3::unsat, "QF_BVFP");
}

TEST(ExtendedValues, FloatingPointWithByteInputReplaysAsMixedTheory) {
  Store store(":memory:");
  auto tx = store.begin();
  Value first = Array{"byte", 0};
  Value pre = Array{"if", Array{"gt", Array{"input_length"}, 0}, eq(first, 7), false};
  tx.put(makeFunction(F, {{}, Type::F32, {true}}, cast(Type::F32, first)));
  tx.put(makeContract(C, F, pre, eq(result, literal(Type::F32, 7))));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner, {.timeoutMs = timeout});
  auto verdict = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(verdict.at("status"), Value("proven")) << json(verdict);
  replay(engine, z3::unsat, "ALL");
}

TEST(ExtendedValues, FloatingPointWitnessAndCastsReplayWithTheWorker) {
  Store store(":memory:");
  auto tx = store.begin();
  Value pre = eq(x, -3.0);
  Value body = Array{"div", Array{"add", x, 1.5}, 2.0};
  tx.put(makeFunction(F, {{Type::F64}, Type::F64}, body));
  tx.put(makeContract(C, F, pre, Array{"gt", result, 0.0}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner, {.timeoutMs = timeout});
  auto verdict = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(verdict.at("status"), Value("disproven")) << json(verdict);
  auto &example = verdict.at("details").at("counterexample");
  EXPECT_EQ(example.at("args"), Value(Array{-3.0}));
  EXPECT_EQ(example.at("actual"), Value(-0.75));
  EXPECT_EQ(runner.execute(engine, F, example.at("args").array()), example.at("actual"));
  replay(engine, z3::sat, "QF_BVFP");
  Value casts = Array{"and", eq(cast(Type::U64, result), literal(Type::U64, 0)),
                      eq(cast(Type::I8, -128.75), literal(Type::I8, -128))};
  auto changed = store.begin();
  changed.put(makeContract(C, F, pre, casts));
  Engine again(store, changed.commit());
  registerVerification(again, Target::native(2), runner, {.timeoutMs = timeout});
  verdict = decode(again.run("verify_contract", C).bytes);
  ASSERT_EQ(verdict.at("status"), Value("proven")) << json(verdict);
  replay(again, z3::unsat, "QF_BVFP");
}

TEST(ExtendedValues, GuardsAgreeAcrossProofPredicateAndWorkerInEvaluationOrder) {
  auto text = Type::string(1);
  auto full = literal(text, "a");
  for (auto &[type, body, reason] : std::vector<std::tuple<Type, Value, std::string>>{
           {Type::I8, Array{"rem", literal(Type::I8, -128), literal(Type::I8, -1)},
            "division"},
           {Type::F64, Array{"div", 1.0, 0.0}, "division"},
           {Type::F64, Array{"mul", std::numeric_limits<double>::max(), 2.0}, "numeric"},
           {Type::F32, cast(Type::F32, 0x1p128), "numeric"},
           {Type::U64, cast(Type::U64, 0x1p64), "numeric"},
           {text, Array{"put", full, 1, 0xd800}, "bounds"},
           {text, Array{"put", full, 0, 0xd800}, "unicode"},
           {text, Array{"append", full, -1}, "capacity"},
           {text, Array{"concat", full, Array{"string", 2, 0}}, "capacity"},
           {text, Array{"slice", full, 1, -1}, "bounds"},
           {Type::I64, Array{"at", Array{"vector", "i64", 2}, 2}, "bounds"},
           {Type::string(2), Array{"string", 2, 0x110000, Array{"div", 0, 0}}, "division"}}) {
    SCOPED_TRACE(json(body));
    Store store(":memory:");
    auto tx = store.begin();
    tx.put(makeFunction(F, {{}, type}, body));
    tx.put(makeContract(C, F, true, true));
    auto valid = NodeID::named("values.safe");
    tx.put(makeFunction(valid, {{}, Type::Bool}, true));
    tx.put(makePropertyTest(P, valid, 11, 1, eq(body, body)));
    Engine engine(store, tx.commit());
    registerVerification(engine, Target::native(), runner, {.timeoutMs = timeout});
    auto verdict = decode(engine.run("verify_contract", C).bytes);
    ASSERT_EQ(verdict.at("status"), Value("disproven")) << json(verdict);
    auto &proof = verdict.at("details").at("counterexample");
    EXPECT_EQ(proof.at("reason"), Value(reason));
    replay(engine, z3::sat,
           type.kind() == Type::Kind::Float || type == Type::U64 ? "QF_BVFP" : "QF_BV");
    auto test = decode(engine.run("run_test", P).bytes);
    ASSERT_EQ(test.at("status"), Value("failed")) << json(test);
    auto &sample = test.at("details").at("counterexample");
    EXPECT_EQ(sample.at("reason"), Value("predicate_" + reason));
    EXPECT_EQ(sample.at("location").at("operation"), proof.at("location").at("operation"));
    try {
      runner.execute(engine, F, proof.at("args").array());
      FAIL() << reason;
    } catch (const GuardFailure &failure) {
      EXPECT_EQ(failure.code, reason);
    }
  }
}

TEST(ExtendedValues, GeneratorKeepsStaticOffsetsAndProducesOnlyValidFrames) {
  auto nested = Type::vector(Type::string(3), 4);
  Signature sig{{nested, Type::F32, Type::F64, Type::U64, Type::I16, Type::U32, Type::I32},
                Type::Bool};
  auto sameWidth = sig;
  sameWidth.parameters[0] = Type::array(Type::I8, nested.width());
  auto a = detail::samples(sig, INT64_MIN, 256);
  auto b = detail::samples(sameWidth, INT64_MIN, 256);
  ASSERT_EQ(a.size(), b.size());
  for (size_t i = 0; i < a.size(); ++i) {
    ASSERT_NO_THROW(sig.validate(a[i]));
    for (size_t j = 1; j < sig.parameters.size(); ++j)
      ASSERT_EQ(a[i][j], b[i][j]);
  }
  EXPECT_TRUE(a.at(0).at(0).array().empty());
  EXPECT_EQ(a.at(3).at(0).array().size(), nested.length());
}
} // namespace
} // namespace graphc::test
