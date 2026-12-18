#include "graphc/API/JSON.h"
#include "graphc/Verification/SMT.h"
#include "graphc/Verification/Verification.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <z3++.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("write"), G = NodeID::named("transform"),
           C = NodeID::named("write.rule"), D = NodeID::named("transform.rule"),
           U = NodeID::named("write.test"), T = NodeID::named("transform.test"),
           P = NodeID::named("transform.property");
const Signature writer{{Type::I64}, Type::I64, {false, true}},
    reader{{Type::I64}, Type::I64, {true, false}},
    transform{{Type::I64}, Type::I64, {true, true}};
const Value arg = Array{"arg", 0}, result = Array{"result"}, length = Array{"output_length"},
            low = Array{"bit_and", arg, 255};

Value emit(Value byte) { return Array{"emit", std::move(byte)}; }
Value at(Value index) { return Array{"output_byte", std::move(index)}; }
Value eq(Value a, Value b) { return Array{"eq", std::move(a), std::move(b)}; }
Value both(Value a, Value b) { return Array{"and", std::move(a), std::move(b)}; }

const Value single = both(eq(length, 1), both(eq(at(0), low), eq(result, low)));
const Value multiple =
    both(eq(length, 3), both(eq(at(0), 65), both(eq(at(1), low), eq(at(2), 66))));
const Value join =
    Array{"let", emit(65), Array{"let", Array{"call", F.str(), arg}, emit(66)}};
const Output expected("ASB");

Evidence evidence(const Report &report, NodeID id) {
  for (auto &item : report.evidence)
    if (item.obligation == id)
      return item;
  throw Error("test", "missing evidence for " + id.str());
}

TEST(Output, CapabilitiesAreExplicitAndPostconditionsReadOnly) {
  for (auto effects : {Effects{}, writer.effects, reader.effects, transform.effects})
    EXPECT_EQ(Effects::parse(effects.value()), effects);
  for (auto &bad : Array{Array{"output", "input"}, Array{"output", "output"},
                         Array{"input", "output", "input"}})
    EXPECT_THROW(Effects::parse(bad), Error);

  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, writer, emit(low)));
  auto reject = [&](Signature sig, Value body) {
    tx.put(makeFunction(G, sig, std::move(body)));
    Engine e(store, tx.preview());
    registerSemantics(e);
    EXPECT_THROW(e.run("type_check", G), Error);
  };
  reject(reader, emit(0));
  reject(reader, Array{"emit_text", "data"});
  reject(writer, Array{"emit_text", 65});
  reject(writer, Array{"emit_text"});
  reject(writer, Array{"emit_text", "abc", 0});
  reject(writer, Array{"let", Array{"emit_text", std::string(MaxStaticTextBytes, 'x')},
                       Array{"emit_text", "!"}});
  EXPECT_THROW(checkPostcondition(eq(Array{"emit_text", "text"}, 4), writer), Error);
  reject(reader, Array{"call", F.str(), arg});
  for (auto &bad : Array{Array{"emit"}, emit(true), length, at(0), Array{"input_length"}})
    reject(writer, bad);
  EXPECT_THROW(checkPredicate(eq(emit(65), 65), writer, true), Error);
  EXPECT_THROW(checkPredicate(eq(length, 0), writer, false), Error);
  EXPECT_THROW(checkPredicate(eq(at(0), 0), reader, true), Error);
  EXPECT_THROW(checkPredicate(eq(at(false), 0), writer, true), Error);
  EXPECT_NO_THROW(checkPredicate(single, writer, true));

  auto unit = makeTest(U, F, {83}, 83, Object{}, TestSuite::Unit, nullptr, &expected);
  auto other = testNode(U, Object{{"subject", F.str()},
                                  {"args", Array{83}},
                                  {"expected", 83},
                                  {"expected_output", Object{{"hex", "415342"}}}});
  EXPECT_EQ(unit.revision, other.revision);
  EXPECT_THROW(checkTest(U, unit.payload, Signature({{Type::I64}, Type::I64})), Error);
  EXPECT_THROW(checkTest(U, makeTest(U, F, {1}, 1).payload, writer), Error);
  EXPECT_THROW(Output::parse(Object{{"hex", "0"}}), Error);
  EXPECT_THROW(Output(std::string(MaxOutputBytes + 1, 0)), Error);
  EXPECT_NE(expected.digest().hex(), Input("ASB").identity().at("digest").string());
  EXPECT_EQ(expected.page(1, 1).at("data"), Value("S"));
  EXPECT_EQ(expected.page(1, 1).at("next"), Value(2));
  EXPECT_EQ(expected.page(3).at("data"), Value(""));
  EXPECT_THROW(expected.page(4), Error);
  EXPECT_THROW(expected.page(0, 0), Error);
  EXPECT_THROW(expected.page(0, 32769), Error);
}

TEST(Output, StaticTextIsOneOperationAndProvesExactUTF8BytesAtSymbolicOffsets) {
  Store store(":memory:");
  auto tx = store.begin();
  std::string literal = std::string(127, 'a') + "🌍" + std::string("\0!", 2);
  Value span = Array{"emit_text", literal};
  Value body = Array{"let", Array{"emit_text", ""},
                     Array{"let", Array{"if", Array{"lt", arg, 0}, emit(65), 0}, span}};
  Value shift = Array{"if", Array{"lt", arg, 0}, 1, 0};
  Value i = Array{"proof_index"};
  Value index = Array{"add", shift, i};
  auto tail = [&](int pos) { return at(Array{"add", shift, pos}); };
  Value prefix =
      Array{"if", both(Array{"ge", i, 0}, Array{"lt", i, 127}), eq(at(index), 97), true};
  Value law = both(eq(length, Array{"add", shift, 133}),
                   both(eq(result, 133),
                        both(prefix, both(eq(tail(127), 240),
                                          both(eq(tail(130), 141),
                                               both(eq(tail(131), 0), eq(tail(132), 33)))))));
  tx.put(makeFunction(F, writer, body));
  tx.put(makeContract(C, F, true, law));
  Output data("A" + literal);
  tx.put(makeTest(T, F, {-1}, 133, Object{}, TestSuite::Unit, nullptr, &data));
  auto snapshot = tx.commit();
  auto target = Target::native(2);
  Engine first(store, snapshot);
  registerVerification(first, target, runner);
  auto pass = verify(first, Policy::Tested);
  ASSERT_TRUE(pass.ok()) << json(pass.value(first));
  EXPECT_EQ(evidence(pass, C).status, Status::Proven);
  auto smt = smtObligation(first, C);
  z3::context fresh;
  z3::solver solver(fresh);
  solver.from_string(smt.violation.c_str());
  EXPECT_EQ(solver.check(), z3::unsat);
  auto ir = first.run("llvm_ir", F).bytes;
  EXPECT_NE(ir.find("private constant [133 x i8]"), std::string::npos);
  EXPECT_EQ(ir.find("memcpy"), std::string::npos);
  Engine warm(store, snapshot);
  registerVerification(warm, target, runner);
  ASSERT_TRUE(verify(warm, Policy::Tested).ok());
  EXPECT_EQ(warm.events("solver_check"), 0u);
  EXPECT_EQ(warm.events("test_case"), 0u);
  EXPECT_EQ(warm.stats("compile").executions, 0u);
  // Keep the length, layout and control flow identical. A one-byte edit
  // must invalidate the concrete example and the universal claim.
  auto edit = store.begin();
  literal[37] = 'b';
  edit.put(makeFunction(F, writer,
                        Array{"let", Array{"emit_text", ""},
                              Array{"let", Array{"if", Array{"lt", arg, 0}, emit(65), 0},
                                    Array{"emit_text", literal}}}));
  auto updated = edit.commit();
  std::optional<Digest> proof;
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine changed(store, updated, mode);
    registerVerification(changed, target, runner);
    auto report = verify(changed, Policy::Tested);
    auto rejected = evidence(report, C);
    ASSERT_EQ(rejected.status, Status::Disproven) << json(report.value(changed));
    const auto &witness = rejected.details.at("counterexample");
    auto prefix = witness.at("args").array()[0].integer() < 0 ? "A" : "";
    EXPECT_EQ(witness.at("output"), prefix + literal);
    EXPECT_EQ(evidence(report, T).details.at("output_mismatch").at("offset"), 38);
    EXPECT_EQ(changed.stats("compile").executedNodes, std::vector<NodeID>{F});
    EXPECT_EQ(changed.events("test_case"), 1u);
    if (proof) {
      EXPECT_EQ(rejected.output, *proof);
    }
    proof = rejected.output;
  }
}

TEST(Output, LargeTextChargesCapacityBeforeAnyWriteAndKeepsSimpleProofsSmall) {
  Store store(":memory:");
  auto tx = store.begin();
  const std::string block(MaxStaticTextBytes, 'z');
  tx.put(makeFunction(F, writer, Array{"emit_text", block}));
  tx.put(makeContract(
      C, F, true,
      both(eq(length, block.size()), both(eq(at(0), 122), eq(at(block.size() - 1), 122)))));
  tx.put(makeFunction(
      G, writer,
      Array{"let", emit(60), Array{"fold", 16, arg, 0, Array{"call", F.str(), arg}}}));
  auto snapshot = tx.commit();
  for (auto opt : {0, 2}) {
    Engine engine(store, snapshot);
    registerVerification(engine, Target::native(opt), runner);
    EXPECT_EQ(checkObligation(engine, C).status, Status::Proven);
    EXPECT_LT(smtObligation(engine, C).violation.size(), 8192u);
    std::string output;
    EXPECT_EQ(runner.execute(engine, G, {1}, nullptr, nullptr, &output), block.size());
    EXPECT_EQ(output, "<" + block);
    output = "untouched";
    try {
      runner.execute(engine, G, {16}, nullptr, nullptr, &output);
      FAIL();
    } catch (const GuardFailure &e) {
      EXPECT_EQ(e.code, "output_limit");
      ASSERT_TRUE(e.location);
      EXPECT_EQ(e.location->path, "");
    }
    EXPECT_EQ(output, "untouched");
  }
  auto edit = store.begin();
  edit.put(makeContract(C, F, true,
                        Array{"if", both(Array{"ge", arg, 0}, Array{"lt", arg, block.size()}),
                              eq(at(arg), 122), true}));
  Engine checked(store, edit.preview());
  registerVerification(checked, Target::native(), runner);
  EXPECT_EQ(checkObligation(checked, C).status, Status::Unsupported);
}

TEST(Output, StrictOrderAcrossBranchesLoopsCallsAndNestedArguments) {
  Store store(":memory:");
  auto tx = store.begin();
  Value index = Array{"local", 1};
  Value byte = Array{"byte", index};
  // Outer emit sees the return value of an emitting call. Exactly one
  // conditional branch runs. Even eagerly evaluated unused results emit.
  Value step = Array{"if", eq(index, arg), emit(Array{"call", F.str(), byte}), emit(46)};
  Value body = Array{"let", emit(91), Array{"let", Array{"fold", 4, 4, 0, step}, emit(93)}};
  tx.put(makeFunction(F, writer, emit(arg)));
  tx.put(makeFunction(G, transform, body));
  auto snapshot = tx.commit();
  Input data(std::string("A\0\xffZ", 4));
  std::vector<Array> rows{{-1}, {0}, {1}, {2}, {3}, {4}};
  std::vector<std::string> bytes{"[....]",        "[AA...]", std::string("[.\0\0..]", 7),
                                 "[..\xff\xff.]", "[...ZZ]", "[....]"};
  for (auto optimization : {0, 2}) {
    Engine engine(store, snapshot);
    registerCompiler(engine, Target::native(optimization));
    std::vector<std::string> captured;
    auto values = runner.executeMany(engine, G, rows, nullptr, &data, &captured);
    EXPECT_EQ(captured, bytes);
    EXPECT_EQ(values, Array(rows.size(), 93));
    EXPECT_THROW(runner.execute(engine, G, {0}, nullptr, &data), Error);
    EXPECT_THROW(runner.executeMany(engine, G, rows, nullptr, nullptr, &captured), Error);
    EXPECT_EQ(captured, bytes);
    auto code = engine.run("llvm_ir", G).bytes;
    EXPECT_NE(code.find(hostSymbol(G, true, transform.effects)), std::string::npos);
    EXPECT_NE(code.find("store i8"), std::string::npos);
    for (auto invalid : {int64_t(-1), int64_t(256), INT64_MAX, INT64_MIN}) {
      std::vector<Array> failing{{65}, {invalid}};
      try {
        runner.executeMany(engine, F, failing, nullptr, nullptr, &captured);
        FAIL();
      } catch (const GuardFailure &e) {
        EXPECT_EQ(e.code, "byte_range");
        EXPECT_EQ(e.index, 1u);
        EXPECT_EQ(e.site, 1u);
      }
      EXPECT_EQ(captured, bytes);
    }
  }
}

TEST(Output, WriterContractIsRelativeToItsOwnSliceAndSurvivesARewrite) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, writer, emit(low)));
  tx.put(makeFunction(G, writer, join));
  tx.put(makeContract(C, F, true, single));
  tx.put(makeContract(D, G, true, multiple, {C}));
  tx.put(makeTest(T, G, {83}, 66, Object{}, TestSuite::Integration, nullptr, &expected));
  tx.put(makePropertyTest(P, G, 42, 256, multiple));
  auto snapshot = tx.commit();
  auto target = Target::native(2);
  Engine first(store, snapshot);
  registerVerification(first, target, runner);
  auto report = verify(first, Policy::Release, 3);
  ASSERT_TRUE(report.ok()) << json(report.value(first));
  ASSERT_EQ(first.events("test_case"), 257u);
  auto caller = evidence(report, D);
  EXPECT_EQ(caller.status, Status::Proven);
  auto smt = smtObligation(first, D);
  EXPECT_EQ(smt.logic, "QF_AUFBV");
  EXPECT_NE(smt.violation.find("bytes_0"), std::string::npos);
  z3::context fresh;
  z3::solver solver(fresh);
  solver.from_string(smt.violation.c_str());
  EXPECT_EQ(solver.check(), z3::unsat);
  Engine warm(store, snapshot);
  registerVerification(warm, target, runner);
  EXPECT_TRUE(verify(warm, Policy::Release).ok());
  EXPECT_EQ(warm.events("test_case"), 0u);
  EXPECT_EQ(warm.events("solver_check"), 0u);
  EXPECT_EQ(warm.stats("compile").executions, 0u);

  auto change = store.begin();
  change.put(makeFunction(F, writer, emit(Array{"bit_and", 255, arg})));
  // Swapping the operands of the mask reaches identical LLVM IR with
  // this toolchain. The compile query must not run when its input is green.
  Engine swapped(store, change.preview());
  registerVerification(swapped, target, runner);
  auto equivalent = verify(swapped, Policy::Release);
  ASSERT_TRUE(equivalent.ok()) << json(equivalent.value(swapped));
  EXPECT_EQ(swapped.run("llvm_ir", F).output, first.run("llvm_ir", F).output);
  EXPECT_EQ(swapped.stats("compile").executions, 0u);
  EXPECT_EQ(swapped.stats("verify_contract").executedNodes, std::vector<NodeID>{C});
  EXPECT_EQ(swapped.stats("run_test").executions, 2u);
  EXPECT_EQ(evidence(equivalent, D).key, caller.key);

  change.put(makeFunction(F, writer, emit(Array{"lshr", Array{"shl", arg, 56}, 56})));
  auto revision = change.commit();
  Engine changed(store, revision);
  registerVerification(changed, target, runner);
  report = verify(changed, Policy::Release);
  ASSERT_TRUE(report.ok()) << json(report.value(changed));
  EXPECT_EQ(changed.stats("compile").executedNodes, std::vector<NodeID>{F});
  EXPECT_EQ(changed.stats("verify_contract").executedNodes, std::vector<NodeID>{C});
  EXPECT_EQ(changed.stats("run_test").executions, 2u);
  EXPECT_EQ(evidence(report, D).key, caller.key);
  EXPECT_EQ(smtObligation(changed, D).violation, smt.violation);
  EXPECT_EQ(changed.stats("smt").executions, 0u);

  auto failure = store.begin();
  failure.put(makeFunction(F, writer, emit(0)));
  Engine broken(store, failure.preview());
  registerVerification(broken, target, runner);
  auto rejected = verify(broken);
  EXPECT_FALSE(rejected.ok());
  EXPECT_EQ(evidence(rejected, C).status, Status::Disproven);
  auto example = evidence(rejected, C).details.at("counterexample");
  EXPECT_EQ(example.at("args"), Value(Array{1}));
  EXPECT_EQ(example.at("output"), Value(std::string(1, '\0')));
  EXPECT_EQ(evidence(rejected, D).status, Status::Unsupported);
  auto details = evidence(rejected, T).details;
  EXPECT_EQ(details.at("actual"), details.at("expected"));
  EXPECT_EQ(details.at("output_mismatch"),
            Value(Object{{"offset", 1}, {"expected", 83}, {"actual", 0}}));
  EXPECT_EQ(evidence(rejected, P).status, Status::Failed);
}

TEST(Output, SafetyAndObservationGuardsMatchReplayAndWeakAssumptionsStayUnknown) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, writer, emit(arg)));
  tx.put(makeContract(C, F, true, true));
  Engine first(store, tx.preview());
  registerVerification(first, Target::native(), runner);
  auto report = verify(first, Policy::Critical);
  auto example = evidence(report, C).details.at("counterexample");
  EXPECT_EQ(example.at("args"), Value(Array{256}));
  EXPECT_EQ(example.at("reason"), Value("byte_range"));
  EXPECT_EQ(example.at("node"), Value(F.str()));
  std::string bytes = "unchanged";
  EXPECT_THROW(runner.execute(first, F, {256}, nullptr, nullptr, &bytes), GuardFailure);
  EXPECT_EQ(bytes, "unchanged");
  tx.put(makeFunction(F, writer, emit(low)));
  tx.put(makeFunction(G, writer, join));
  tx.put(makeContract(D, G, true, true, {C}));
  Engine weak(store, tx.preview());
  registerVerification(weak, Target::native(), runner);
  auto assumed = evidence(verify(weak, Policy::Critical), D);
  EXPECT_EQ(assumed.status, Status::Unknown);
  EXPECT_FALSE(assumed.reusable);
  EXPECT_TRUE(assumed.details.at("counterexample").at("abstract").boolean());
  EXPECT_EQ(assumed.details.at("counterexample").at("reason"), Value("output_limit"));

  auto impossible = eq(at(1), 0);
  tx.put(makeContract(C, F, true, impossible));
  tx.put(makePropertyTest(P, F, 42, 5, impossible));
  Engine invalid(store, tx.preview());
  registerVerification(invalid, Target::native(), runner);
  report = verify(invalid);
  example = evidence(report, C).details.at("counterexample");
  EXPECT_EQ(example.at("reason"), Value("bounds"));
  EXPECT_EQ(example.at("output"), Value(std::string(1, '\0')));
  EXPECT_EQ(example.at("location").at("operation"), Value("output_byte"));
  EXPECT_EQ(evidence(report, P).details.at("counterexample").at("reason"),
            Value("predicate_bounds"));
}

TEST(Output, BoundedSymbolicWritesFollowTheSameActivePathAsNativeCode) {
  Store store(":memory:");
  auto tx = store.begin();
  Value index = Array{"local", 1};
  Value cond = Array{"lt", index, arg};
  Value step = Array{"if", cond, emit(Array{"add", index, 65}), 0};
  tx.put(makeFunction(F, writer, Array{"fold", 4, 4, 0, step}));
  auto pre = both(Array{"ge", arg, 0}, Array{"le", arg, 4});
  auto post =
      both(eq(length, arg), Array{"if", eq(arg, 0), true,
                                  eq(at(Array{"sub", arg, 1}), Array{"add", arg, 64})});
  tx.put(makeContract(C, F, pre, post));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine, Policy::Critical);
  EXPECT_TRUE(report.ok()) << json(report.value(engine));
  for (int64_t i = 0; i < 5; ++i) {
    std::string output;
    runner.execute(engine, F, {i}, nullptr, nullptr, &output);
    EXPECT_EQ(output, std::string("ABCD").substr(0, i));
  }
}

TEST(Output, SemanticLimitAndBatchResourceLimitHaveDifferentOutcomes) {
  Store store(":memory:");
  auto tx = store.begin();
  Value full = Array{"fold", MaxIterations, arg, 0, emit(65)};
  tx.put(makeFunction(F, writer, full));
  tx.put(makeFunction(G, writer, Array{"let", full, emit(0)}));
  Engine engine(store, tx.preview());
  registerCompiler(engine, Target::native(2));
  std::string bytes;
  EXPECT_EQ(runner.execute(engine, F, {MaxIterations}, nullptr, nullptr, &bytes), Value(65));
  ASSERT_EQ(bytes.size(), MaxOutputBytes);
  EXPECT_TRUE(std::all_of(bytes.begin(), bytes.end(), [](char c) { return c == 'A'; }));
  bytes = "unchanged";
  try {
    runner.execute(engine, G, {MaxIterations}, nullptr, nullptr, &bytes);
    FAIL();
  } catch (const GuardFailure &e) {
    EXPECT_EQ(e.code, "output_limit");
    ASSERT_TRUE(e.location);
    EXPECT_EQ(e.location->path, "/2");
  }
  EXPECT_EQ(bytes, "unchanged");
  std::vector<Array> rows{{MaxIterations}, {1}};
  std::vector<std::string> captured;
  try {
    runner.executeMany(engine, F, rows, nullptr, nullptr, &captured);
    FAIL();
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "limit");
  }
  EXPECT_TRUE(captured.empty());
}
} // namespace
} // namespace graphc::test
