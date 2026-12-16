#include "../TestStore.h"
#include "graphc/API/JSON.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("byte"), G = NodeID::named("count"), C = NodeID::named("claim"),
           D = NodeID::named("next"), P = NodeID::named("property"),
           T = NodeID::named("test");
const Value length = Array{"input_length"}, arg = Array{"arg", 0}, byte = Array{"byte", arg},
            result = Array{"result"},
            inRange = Array{"and", Array{"ge", arg, 0}, Array{"lt", arg, length}};
const Signature readSig{{Type::I64}, Type::I64, {true}}, pure{{Type::I64}, Type::I64};
const Value safe = Array{"if", inRange, byte, -1};

TEST(Input, CanonicalBytesAndStrictCapabilityDeclarations) {
  EXPECT_EQ(Input::parse("a").value(), Input::parse(Object{{"hex", "61"}}).value());
  EXPECT_EQ(Input::parse(Object{{"hex", "00FF"}}).value(), Value(Object{{"hex", "00ff"}}));
  EXPECT_EQ(Input::parse(Object{{"hex", ""}}).value(), Value(""));
  EXPECT_EQ(Input::parse(Object{{"hex", "0068"}}).bytes().size(), 2u);
  for (auto &value :
       Array{false, 0, Array{}, Object{}, Object{{"hex", "00 "}}, Object{{"hex", "1"}},
             Object{{"hex", "gh"}}, Object{{"hex", "00"}, {"path", "name"}}})
    EXPECT_THROW(Input::parse(value), Error);
  EXPECT_THROW(Input(std::string(MaxInputBytes + 1, 'z')), Error);
  for (auto &effects : Array{true, Array{"time"}, Array{"output", "input"},
                             Array{"input", "input"}, Array{"input", "network"}})
    EXPECT_THROW(Effects::parse(effects), Error);
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, readSig, byte));
  for (auto &expr : Array{length, byte, Array{"call", F.str(), arg}}) {
    tx.put(makeFunction(G, pure, expr));
    Engine e(store, tx.preview());
    registerSemantics(e);
    EXPECT_THROW(e.run("type_check", G), Error);
  }
  for (auto &expr : Array{Array{"input_length", 1}, Array{"byte"}, Array{"byte", true}}) {
    tx.put(makeFunction(G, readSig, expr));
    Engine e(store, tx.preview());
    registerSemantics(e);
    EXPECT_THROW(e.run("type_check", G), Error);
  }
  EXPECT_THROW(checkPredicate(Array{"gt", length, 0}, pure, false), Error);
  auto bytes = Input::parse("hi");
  auto a = makeTest(T, F, {1}, 105, Object{}, TestSuite::Unit, &bytes);
  auto b = testNode(T, Object{{"subject", F.str()},
                              {"args", Array{1}},
                              {"expected", 105},
                              {"input", Object{{"hex", "6869"}}}});
  EXPECT_EQ(a.revision, b.revision);
  EXPECT_THROW(checkTest(T, a.payload, pure), Error);
  EXPECT_THROW(checkTest(T, makeTest(T, F, {1}, 105).payload, readSig), Error);
}

TEST(Input, NativeCallsAndPropertyPredicatesObserveOneImmutableSnapshot) {
  Store store(":memory:");
  auto tx = store.begin();
  auto input = Input::parse(Object{{"hex", "00807fff"}});
  auto empty = Input("");
  tx.put(makeFunction(F, readSig, safe));
  tx.put(makeFunction(G, readSig, Array{"call", F.str(), arg}));
  auto post = Array{"eq", result, safe};
  tx.put(makeContract(C, F, true, post));
  tx.put(makeContract(D, G, true, post, {C}));
  tx.put(makePropertyTest(P, G, 42, 256, post, Object{}, &input));
  tx.put(makeTest(T, G, {1}, 128, Object{}, TestSuite::Integration, &input));
  tx.put(makeFuzzTest(NodeID::named("fuzz"), F, 1, 16, Object{}, &empty));
  auto snapshot = tx.commit();
  for (auto opt : {0, 2}) {
    Engine engine(store, snapshot);
    registerVerification(engine, Target::native(opt), runner);
    auto report = verify(engine, Policy::Release, 2);
    ASSERT_TRUE(report.ok()) << json(report.value(engine));
    EXPECT_EQ(engine.events("test_case"), 273u);
    EXPECT_THROW(runner.execute(engine, G, {0}), Error);
    std::vector<Array> cases{{-1}, {0}, {1}, {2}, {3}, {4}, {INT64_MIN}, {INT64_MAX}};
    EXPECT_EQ(runner.executeMany(engine, G, cases, nullptr, &input),
              (Array{-1, 0, 128, 127, 255, -1, -1, -1}));
    EXPECT_EQ(runner.execute(engine, G, {0}, nullptr, &empty), Value(-1));
    EXPECT_NE(engine.run("llvm_ir", F).bytes.find(inputSymbol(F)), std::string::npos);
    Engine repeated(store, snapshot);
    registerVerification(repeated, Target::native(opt), runner);
    EXPECT_TRUE(verify(repeated, Policy::Release).ok());
    EXPECT_EQ(repeated.events("solver_check"), 0u);
    EXPECT_EQ(repeated.events("test_case"), 0u);
  }
  auto next = store.begin();
  auto fixture = Input("12");
  next.put(makeTest(T, G, {1}, 128, Object{}, TestSuite::Integration, &fixture));
  auto edited = next.commit();
  Engine invalidated(store, edited);
  registerVerification(invalidated, Target::native(), runner);
  auto report = verify(invalidated);
  EXPECT_FALSE(report.ok());
  EXPECT_EQ(invalidated.stats("compile").executions, 0u);
  EXPECT_EQ(invalidated.stats("run_test").executedNodes, std::vector{T});
  EXPECT_EQ(invalidated.events("solver_check"), 0u);
  auto observation = decode(invalidated.run("run_test", T).bytes);
  EXPECT_EQ(observation.at("details").at("actual"), Value(50));
  EXPECT_EQ(observation.at("details").at("input"), fixture.identity());
  Engine fresh(store, edited, CacheMode::Disabled);
  registerVerification(fresh, Target::native(), runner);
  EXPECT_EQ(invalidated.run("run_test", T).bytes, fresh.run("run_test", T).bytes);
}

TEST(Input, EffectChangesInvalidateCallersAndRequireSpecificationAccess) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, pure, arg));
  tx.put(makeFunction(G, pure, Array{"call", F.str(), arg}));
  auto base = tx.commit();
  Engine original(store, base);
  registerVerification(original, Target::native(), runner);
  EXPECT_EQ(runner.execute(original, G, {1}), Value(1));
  Input input("ABC");
  EXPECT_THROW(runner.execute(original, G, {0}, nullptr, &input), Error);
  auto edit = store.begin();
  edit.put(makeFunction(F, readSig, byte));
  auto candidate = edit.preview();
  EXPECT_THROW(authorize(base, candidate, Access::Implementation), Error);
  EXPECT_NE(base.at(F).fingerprint(DependencyKind::ABI),
            candidate.at(F).fingerprint(DependencyKind::ABI));
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine invalid(store, candidate, mode);
    registerVerification(invalid, Target::native(), runner);
    auto report = verify(invalid);
    ASSERT_FALSE(report.ok());
    EXPECT_EQ(report.diagnostics.front().at("node"), Value(G.str()));
    EXPECT_THROW(invalid.run("compile", G), Error);
  }
  edit.put(makeFunction(G, readSig, Array{"call", F.str(), arg}));
  Engine changed(store, edit.commit());
  registerCompiler(changed, Target::native());
  EXPECT_EQ(runner.execute(changed, G, {1}, nullptr, &input), Value(66));
  EXPECT_EQ(changed.stats("compile").executions, 2u);
  for (auto index : Array{-1, 3, INT64_MIN, INT64_MAX}) {
    try {
      runner.execute(changed, G, {index}, nullptr, &input);
      FAIL();
    } catch (const GuardFailure &failure) {
      EXPECT_EQ(failure.code, "bounds");
      EXPECT_EQ(failure.node, F.str());
    }
  }
}

TEST(Input, SolverWitnessesAreBoundedCanonicalAndReplayable) {
  Store store(":memory:");
  auto prove = [&](Value body, Value pre, Value post) {
    auto tx = store.begin();
    tx.put(makeFunction(F, readSig, body));
    tx.put(makeContract(C, F, pre, post));
    Engine engine(store, tx.commit());
    registerVerification(engine, Target::native(), runner);
    auto report = verify(engine);
    if (report.evidence.size() != 1)
      throw Error("test", json(report.value(engine, true)));
    return report.evidence.front();
  };
  auto valid = Array{"and", Array{"ge", result, 0}, Array{"lt", result, 256}};
  EXPECT_EQ(prove(byte, inRange, valid).status, Status::Proven);
  EXPECT_EQ(prove(length, true, Array{"le", result, MaxInputBytes}).status, Status::Proven);
  auto full = prove(length, Array{"eq", length, MaxInputBytes}, false);
  ASSERT_EQ(full.status, Status::Disproven);
  EXPECT_EQ(full.details.at("counterexample").at("input_length"), Value(MaxInputBytes));
  auto impossible = prove(length, Array{"gt", length, MaxInputBytes}, true);
  EXPECT_EQ(impossible.status, Status::Unsupported);
  auto failure = prove(byte, true, true);
  ASSERT_EQ(failure.status, Status::Disproven);
  auto witness = failure.details.at("counterexample");
  EXPECT_EQ(witness.at("input"), Value(""));
  EXPECT_EQ(witness.at("args"), Value(Array{0}));
  EXPECT_EQ(witness.at("reason"), Value("bounds"));
  auto claim = prove(byte, inRange, Array{"lt", result, 255});
  ASSERT_EQ(claim.status, Status::Disproven) << json(claim.details);
  auto example = claim.details.at("counterexample");
  ASSERT_TRUE(example.at("canonical").boolean());
  EXPECT_EQ(example.at("input"), Value(Object{{"hex", "ff"}}));
  EXPECT_EQ(example.at("args"), Value(Array{0}));
  auto input = Input::parse(example.at("input"));
  Engine replay(store, store.head());
  registerCompiler(replay, Target::native(2));
  EXPECT_EQ(runner.execute(replay, F, example.at("args").array(), nullptr, &input),
            example.at("actual"));
  auto longer = prove(length, Array{"eq", length, 4097}, false);
  ASSERT_EQ(longer.status, Status::Disproven);
  EXPECT_FALSE(longer.reusable);
  EXPECT_TRUE(longer.details.at("counterexample").at("input_omitted").boolean());
}

TEST(Input, ShortFoldsUseByteSemanticsAndRejectOversizedProofs) {
  Store store(":memory:");
  auto tx = store.begin();
  auto state = Array{"local", 0}, index = Array{"local", 1};
  auto sum = Array{"fold", 4, length, 0, Array{"add", state, Array{"byte", index}}};
  tx.put(makeFunction(F, readSig, sum));
  tx.put(makeContract(C, F, Array{"le", length, 4},
                      Array{"and", Array{"ge", result, 0}, Array{"le", result, 1020}}));
  auto input = Input::parse(Object{{"hex", "0001ff80"}});
  tx.put(makePropertyTest(P, F, 5, 16, Array{"eq", result, sum}, Object{}, &input));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine));
  EXPECT_EQ(runner.execute(engine, F, {1}, nullptr, &input), Value(384));
  auto change = store.begin();
  change.put(makeFunction(F, readSig, Array{"fold", MaxIterations, length, 0, state}));
  Engine limited(store, change.preview());
  registerVerification(limited, Target::native(), runner);
  EXPECT_EQ(decode(limited.run("verify_contract", C).bytes).at("status"),
            Value("unsupported"));
}
} // namespace
} // namespace graphc::test
