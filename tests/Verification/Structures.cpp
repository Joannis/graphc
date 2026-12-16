#include "../TestStore.h"
#include "graphc/API/JSON.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>
#include <limits>

namespace graphc::test {
namespace {

const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("read"), G = NodeID::named("proxy"),
           C = NodeID::named("contract"), P = NodeID::named("check"),
           D = NodeID::named("caller");
const Value arg = Array{"arg", 0}, pos = Array{"arg", 1}, state = Array{"local", 0},
            index = Array{"local", 1}, result = Array{"result"};
constexpr auto I = Type::I64, B = Type::Bool;
const Type pairType = Type::record({{"valid", B}, {"item", I}});
const Type items = Type::array(pairType, 3);
const Type codes = Type::enumeration({"missing", "unknown"});
const Type outcome = Type::result(pairType, codes);
const Signature lookup{{items, I}, outcome};

Value literal(const Type &type, Value v) {
  return Array{"literal", type.value(), std::move(v)};
}
Value pair(int64_t value, bool valid = true) {
  return Object{{"item", value}, {"valid", valid}};
}

TEST(Structures, DescriptorsFramesAndSignatureValidation) {
  auto record = pair(-7, false);
  auto success = Object{{"ok", record}};
  auto error = Object{{"error", "unknown"}};
  EXPECT_EQ(outcome.width(), 4u);
  EXPECT_EQ(outcome.flatten(success), (std::vector<int64_t>{1, -7, 0, 0}));
  EXPECT_EQ(outcome.flatten(error), (std::vector<int64_t>{0, 0, 0, 1}));
  for (auto &value : Array{success, error})
    EXPECT_EQ(outcome.expand(outcome.flatten(value)), value);
  for (auto &frame : std::vector<std::vector<int64_t>>{{},
                                                       {0, 0, 0, 0, 1},
                                                       {0, 1, 0, 0},
                                                       {1, 1, 0, 1},
                                                       {1, 0, -1, 0},
                                                       {2, 0, 1, 0},
                                                       {0, 0, 0, 2},
                                                       {0, 0, 0, -1}})
    EXPECT_THROW(outcome.expand(frame), Error);
  EXPECT_EQ(Signature::parse(lookup.value()), lookup);
  EXPECT_TRUE(lookup.framed());
  EXPECT_EQ(lookup.inputWidth(), 7u);
  for (auto &descriptor : Array{
           Object{{"array", "i64"}, {"length", 0}}, Object{{"array", "i64"}, {"length", 65}},
           Object{{"array", pairType.value()}, {"length", 33}}, Object{{"enum", Array{}}},
           Object{{"enum", Array{"A", "A"}}}, Object{{"record", Object{}}},
           Object{{"record", Object{{"x.y", "i64"}}}}, Object{{"enum", Array{"0foo"}}},
           Object{{"enum", Array{"a\"b"}}}, Object{{"enum", Array{std::string(64, 'x')}}},
           Object{{"error", "i64"}}, Object{{"ok", "i64"}, {"error", "bad"}}})
    EXPECT_THROW(Type::parse(descriptor), Error);
  Type nested = I;
  for (size_t i = 0; i < MaxTypeDepth; ++i)
    nested = Type::array(nested, 1);
  EXPECT_EQ(Type::parse(nested.value()), nested);
  EXPECT_THROW(Type::array(nested, 1), Error);
  Signature tooWide{{Type::array(I, 64), B}, I};
  EXPECT_THROW(Signature::parse(tooWide.value()), Error);
  EXPECT_THROW(lookup.validate({Array{record, record}, 0}), Error);
  EXPECT_THROW(lookup.validate({Array{record, record, record}, true}), Error);
  EXPECT_THROW(outcome.validate(Object{{"ok", record}, {"error", "missing"}}), Error);
  EXPECT_THROW(outcome.validate(Object{{"error", "wrong"}}), Error);
  EXPECT_THROW(pairType.validate(Object{{"item", 1}, {"valid", 1}}), Error);
  EXPECT_THROW(pairType.validate(Object{{"item", 1}, {"bad", true}}), Error);
}

TEST(Structures, StrictTypingAndLiteralDataDoNotIntroduceDependencies) {
  Store store(":memory:");
  auto tx = store.begin();
  for (auto &malformed :
       Array{Array{"length", 0}, Array{"array"}, Array{"array", true, 1},
             Array{"at", arg, true}, Array{"put", arg, pos, 42}, Array{"record", Object{}},
             Array{"field", Array{"at", arg, 0}, "x"}, Array{"field", arg, "valid"},
             Array{"with", Array{"at", arg, 0}, "item", true}, Array{"unwrap", arg},
             Array{"is_ok", 1}, Array{"add", arg, arg}, Array{"lt", arg, arg},
             Array{"eq", arg, 0}, literal(items, Array{1, 2, 3}),
             literal(outcome, Object{{"error", "notACase"}})}) {
    tx.put(makeFunction(F, lookup, malformed));
    Engine engine(store, tx.preview());
    registerSemantics(engine);
    EXPECT_THROW(engine.run("type_check", F), Error);
  }
  auto array = Type::array(Type::enumeration({"call", "assert"}), 2);
  auto fn = makeFunction(F, Signature{{}, array}, literal(array, Array{"call", "assert"}));
  EXPECT_TRUE(fn.dependencies.empty());
  tx.put(fn);
  Engine engine(store, tx.commit());
  registerCompiler(engine, Target::native());
  EXPECT_EQ(runner.execute(engine, F, {}), Value(Array{"call", "assert"}));
}

TEST(Structures, RepeatedWideValuesAreBoundedBeforeMaterialization) {
  Store store(":memory:");
  auto tx = store.begin();
  auto rejected = [&](const Type &type, unsigned depth) {
    Signature sig{{type}, type};
    Value body = arg;
    for (unsigned i = 0; i < depth; ++i)
      body = Array{"if", true, body, body};
    tx.put(makeFunction(F, sig, body));
    Engine e(store, tx.preview());
    registerSemantics(e);
    try {
      e.run("type_check", F);
      FAIL();
    } catch (const Error &error) {
      EXPECT_EQ(error.code, "limit") << error.what();
    }
  };
  rejected(Type::array(I, 64), 9);
  std::vector<std::string> labels;
  for (size_t i = 0; i < 64; ++i)
    labels.push_back(std::string(58, 'x') + std::to_string(i));
  std::map<std::string, Type> fields;
  for (size_t i = 0; i < 64; ++i)
    fields.emplace("k" + std::to_string(i), Type::enumeration(labels));
  rejected(Type::record(std::move(fields)), 4);
}

TEST(Structures, MixedCallsGuardsAndPropertyCases) {
  Store store(":memory:");
  auto tx = store.begin();
  Value valid = Array{"and", Array{"ge", pos, 0}, Array{"lt", pos, Array{"length", arg}}};
  Value read = Array{"at", arg, pos};
  Value found = Array{"ok", codes.value(), read};
  Value missing = Array{"error", pairType.value(), literal(codes, "missing")};
  Value body = Array{"if", valid, found, missing};
  Value post =
      Array{"if", valid,
            Array{"and", Array{"is_ok", result}, Array{"eq", Array{"unwrap", result}, read}},
            Array{"eq", Array{"unwrap_error", result}, literal(codes, "missing")}};
  tx.put(makeFunction(F, lookup, body));
  tx.put(makeFunction(G, lookup, Array{"call", F.str(), arg, pos}));
  tx.put(makeContract(C, F, true, post));
  tx.put(makeContract(D, G, true, Array{"eq", result, body}, {C}));
  tx.put(makePropertyTest(P, G, 42, 256, post));
  Value rows = Array{pair(-1), pair(14, false), pair(88)};
  Value success = Object{{"ok", pair(14, false)}};
  Value failure = Object{{"error", "missing"}};
  tx.put(makeTest(NodeID::named("read one"), G, {rows, 1}, success, Object{},
                  TestSuite::Integration));
  auto snapshot = tx.commit();
  for (auto opt : {0, 2}) {
    Engine engine(store, snapshot);
    registerVerification(engine, Target::native(opt), runner);
    auto report = verify(engine);
    ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
    EXPECT_EQ(engine.events("test_case"), 257u);
    EXPECT_EQ(runner.execute(engine, G, {rows, 1}), success);
    EXPECT_EQ(runner.execute(engine, G, {rows, -1}), failure);
    EXPECT_EQ(runner.execute(engine, G, {rows, 3}), failure);
    EXPECT_EQ(runner.execute(engine, G, {rows, INT64_MIN}), failure);
    EXPECT_THROW(runner.execute(engine, G, {Array{1, 2, 3}, 2}), Error);
    EXPECT_NE(engine.run("mlir", F).bytes.find("llvm.load"), std::string::npos);
    EXPECT_NE(engine.run("llvm_ir", F).bytes.find(frameSymbol(F)), std::string::npos);
    Engine again(store, snapshot);
    registerVerification(again, Target::native(opt), runner);
    EXPECT_TRUE(verify(again).ok());
    EXPECT_EQ(again.events("test_case"), 0u);
    EXPECT_EQ(again.events("solver_check"), 0u);
    EXPECT_EQ(again.stats("compile").executions, 0u);
  }
}

TEST(Structures, FullWidthFramesAcrossIndependentObjectsAndMaximumBatch) {
  Store store(":memory:");
  auto tx = store.begin();
  auto type = Type::array(pairType, 32);
  Signature sig{{type}, type};
  tx.put(makeFunction(F, sig, arg));
  tx.put(makeFunction(G, sig, Array{"call", F.str(), arg}));
  auto snapshot = tx.commit();
  Array argument;
  for (size_t i = 0; i < 32; ++i)
    argument.push_back(pair(static_cast<int64_t>(i) - 16, i % 2));
  std::vector<Array> cases(256, Array{argument});
  for (auto opt : {0, 2}) {
    Engine engine(store, snapshot);
    registerCompiler(engine, Target::native(opt));
    auto batch = runner.executeMany(engine, G, cases);
    EXPECT_EQ(batch, Array(256, Value(argument)));
  }
}

TEST(Structures, RecordAndArrayUpdatesThroughLoops) {
  Store store(":memory:");
  auto tx = store.begin();
  auto read = Array{"at", state, index};
  auto changed = Array{"with", read, "valid", Array{"not", Array{"field", read, "valid"}}};
  auto step = Array{"put", state, index, changed};
  auto body = Array{"fold", 3, Array{"length", arg}, arg, step};
  tx.put(makeFunction(F, Signature{{items}, items}, body));
  Value check = Array{"and", Array{"ne", arg, result}, Array{"eq", body, result}};
  tx.put(makePropertyTest(P, F, 42, 256, check));
  tx.put(makeContract(C, F, true, check));
  tx.put(makeFunction(
      G, Signature{{items}, pairType},
      Array{"record",
            Object{
                {"item", Array{"field", Array{"at", Array{"call", F.str(), arg}, 1}, "item"}},
                {"valid", false}}}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  Array rows{pair(-2), pair(7, false), pair(9)};
  EXPECT_EQ(runner.execute(engine, F, {Value(rows)}),
            Value(Array{pair(-2, false), pair(7), pair(9, false)}));
  EXPECT_EQ(runner.execute(engine, G, {Value(rows)}), pair(7, false));
}

TEST(Structures, ConcreteWitnessesAndStrictFirstFailureAgreeWithWorker) {
  Store store(":memory:");
  auto badIndex = Array{"at", arg, pos};
  auto badPayload = Array{"div", 1, 0};
  auto failedRecord = Array{"record", Object{{"item", badPayload}, {"valid", false}}};
  auto badPut = Array{"put", arg, pos, failedRecord};
  auto badLength = Array{"length", badPut};
  for (auto &[signature, body, reason] :
       std::vector<std::tuple<Signature, Value, std::string>>{
           {{{items, I}, pairType}, badIndex, "bounds"},
           {{{items, I}, I}, badLength, "division"},
           {{{outcome}, pairType}, Array{"unwrap", arg}, "variant"},
           {{{outcome}, codes}, Array{"unwrap_error", arg}, "variant"}}) {
    auto tx = store.begin();
    tx.put(makeFunction(F, signature, body));
    tx.put(makeContract(C, F, true, true));
    Engine engine(store, tx.commit());
    registerVerification(engine, Target::native(), runner);
    auto report = verify(engine);
    ASSERT_EQ(report.evidence.size(), 1u) << json(report.value(engine, true));
    ASSERT_EQ(report.evidence.front().status, Status::Disproven)
        << json(report.value(engine, true));
    auto counterexample = report.evidence.front().details.at("counterexample");
    EXPECT_EQ(counterexample.at("reason"), Value(reason));
    try {
      runner.execute(engine, F, counterexample.at("args").array());
      FAIL() << reason;
    } catch (const GuardFailure &failure) {
      EXPECT_EQ(failure.code, reason);
      EXPECT_EQ(failure.node, F.str());
    }
  }
}

TEST(Structures, CanonicalPaddingAndTagsConstrainAbstractReturns) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature sig{{outcome}, outcome};
  tx.put(makeFunction(F, sig, arg));
  tx.put(makeContract(C, F, true, true));
  tx.put(makeFunction(G, sig, Array{"call", F.str(), arg}));
  Value value = Array{"unwrap", result};
  Value error = Array{"unwrap_error", result};
  Value ok = Array{"ok", codes.value(), value};
  Value allowed = Array{"or", Array{"eq", error, literal(codes, "missing")},
                        Array{"eq", error, literal(codes, "unknown")}};
  Value post = Array{
      "if", Array{"is_ok", result}, Array{"eq", result, ok},
      Array{"and", allowed, Array{"eq", result, Array{"error", pairType.value(), error}}}};
  tx.put(makeContract(D, G, true, post, {C}));
  tx.put(makePropertyTest(P, G, 5, 50, post));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  auto change = store.begin();
  change.put(makeContract(C, F, true, Array{"ne", arg, result}));
  Engine disproven(store, change.commit());
  registerVerification(disproven, Target::native(), runner);
  auto model = decode(disproven.run("verify_contract", C).bytes);
  auto witness = model.at("details").at("counterexample");
  EXPECT_EQ(witness.at("args").array().front(), Value(Object{{"error", "missing"}}));
  EXPECT_EQ(witness.at("actual"), runner.execute(disproven, F, witness.at("args").array()));
}

} // namespace
} // namespace graphc::test
