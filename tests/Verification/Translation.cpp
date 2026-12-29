#include "../../lib/Lowering/Materialize.h"
#include "../../lib/Verification/Analysis.h"
#include <bit>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const NodeID subject = NodeID::named("translation.entry");
const Value a = Array{"arg", 0}, b = Array{"arg", 1};

std::string testIR(Context &ctx, NodeID id, const Target &target) {
  if (target.optimization == 5)
    return lowerMLIR(detail::runtimeModule(ctx, id, true), id, target);
  auto typed = Function::deserialize(ctx.query("type_check", id));
  return lowerMLIR(materialize(typed), id, target);
}

Value checkIR(const Target &target, std::string before = {}, std::string after = {},
              Value body = Array{"add", a, b},
              Signature sig = {{Type::I64, Type::I64}, Type::I64}) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(subject, sig, body));
  Engine engine(store, tx.preview());
  registerSemantics(engine);
  // Simulate a faulty lowering pass. Neither the source graph nor its
  // symbolic semantics changes. Never link the mutated module.
  engine.define("llvm_ir", "mutation", Array{target.identity(), before, after},
                [&](Context &ctx, NodeID id, const Value &) {
                  auto ir = testIR(ctx, id, target);
                  if (!before.empty()) {
                    auto start = ir.find(before);
                    if (start == std::string::npos)
                      throw Error("test", "instruction missing from compiler output");
                    auto length =
                        after.empty() ? ir.find('\n', start) - start : before.size();
                    ir.replace(start, length, after);
                  }
                  return ir;
                });
  detail::registerTranslation(engine, target, {});
  auto proof = engine.run("validate_translation", subject);
  EXPECT_EQ(engine.events("jit_link"), 0u);
  return decode(proof.bytes);
}

Value localByteBody() {
  const Value local = Array{"local", 0};
  const Value push =
      Array{"let", Array{"push", local, 65}, Array{"push", Array{"local", 1}, 66}};
  return Array{"let", Array{"alloc", "bytes", 4},
               Array{"let", Array{"mut", local, push}, Array{"at", Array{"local", 1}, a}}};
}

TEST(Translation, VerifiesLocalByteStackAndRejectsBadMemoryAccesses) {
  Signature sig{{Type::I64}, Type::I64};
  sig.effects.memory = true;
  auto body = localByteBody();
  auto target = Target::native(5);
  EXPECT_EQ(checkIR(target, {}, {}, body, sig).at("status"), Value("proven"));
  EXPECT_EQ(checkIR(target, "store i8 65", "store i8 67", body, sig).at("status"),
            Value("unknown"));
  EXPECT_EQ(checkIR(target, "store i8 65", "", body, sig).at("status"), Value("unknown"));
  EXPECT_EQ(checkIR(target, "alloca i8, i64 4", "alloca i8, i64 1", body, sig).at("status"),
            Value("unknown"));
  EXPECT_EQ(checkIR(target, "load i8", "load volatile i8", body, sig).at("status"),
            Value("unsupported"));
}

TEST(Translation, ChecksRealLoweringsAndCatchesAnArithmeticMutation) {
  for (auto &triple : Target::triples()) {
    auto target = Target::forTriple(triple.string(), 2);
    EXPECT_EQ(checkIR(target).at("status"), Value("proven"));
    auto changed = checkIR(target, "add i64", "sub i64");
    EXPECT_EQ(changed.at("status"), Value("disproven"));
    auto &example = changed.at("counterexample");
    EXPECT_EQ(example.at("args"), Value(Array{0, 1}));
    EXPECT_EQ(example.at("source").at("result"), Value(1));
    EXPECT_EQ(example.at("lowered").at("result"), Value(-1));
  }
}
TEST(Translation, PreservesEnclosingOperationsWhenRelaxingDivision) {
  // A rewritten division must retain the enclosing addition and truncation.
  // Changing the addition still changes the low byte on every successful path.
  auto narrowed = Array{"cast", "u8", Array{"add", Array{"div", a, b}, 7}};
  Signature sig{{Type::I64, Type::I64}, Type::U8};
  auto target = Target::native();
  EXPECT_EQ(checkIR(target, {}, {}, narrowed, sig).at("status"), Value("proven"));
  EXPECT_EQ(checkIR(target, "add i64", "sub i64", narrowed, sig).at("status"),
            Value("disproven"));
}
TEST(Translation, ChecksFailureReasonAndPublicABI) {
  auto target = Target::native();
  auto guard =
      checkIR(target, "graphc_fail(i64 1,", "graphc_fail(i64 2,", Array{"div", a, b});
  EXPECT_EQ(guard.at("status"), Value("disproven"));
  EXPECT_EQ(guard.at("counterexample").at("lowered").at("guard"), Value("assertion"));
  EXPECT_EQ(guard.at("counterexample").at("source").at("guard"), Value("division"));
  auto bridge =
      checkIR(target, "zext i1", "sext i1", Array{"not", a}, {{Type::Bool}, Type::Bool});
  EXPECT_EQ(bridge.at("status"), Value("disproven"));
  EXPECT_EQ(bridge.at("counterexample").at("lowered").at("invalid_slot_encoding"),
            Value(true));
}
TEST(Translation, RequiresEveryMemberOfFoldedConstantsToBeDefined) {
  Signature sig{{Type::I64}, Type::record({{"flag", Type::Bool}, {"value", Type::I64}})};
  Value partial = Array{"record", Object{{"flag", false}, {"value", a}}};
  Value zeros = Array{"record", Object{{"flag", false}, {"value", 0}}};
  for (auto &triple : Target::triples()) {
    auto target = Target::forTriple(triple.string());
    EXPECT_EQ(checkIR(target, {}, {}, partial, sig).at("status"), Value("proven"));
    EXPECT_EQ(checkIR(target, {}, {}, zeros, sig).at("status"), Value("proven"));
    auto changed =
        checkIR(target, "{ i1 false, i64 poison }", "{ i1 true, i64 poison }", partial, sig);
    EXPECT_EQ(changed.at("status"), Value("disproven"));
    auto hole = checkIR(target, "{ i1 false, i64 poison }", "poison", partial, sig);
    EXPECT_EQ(hole.at("status"), Value("unsupported"));
    EXPECT_NE(hole.at("reason").string().find("undefined aggregate member"),
              std::string::npos);
    auto wrong = checkIR(target, "zeroinitializer", "{ i1 false, i64 1 }", zeros, sig);
    EXPECT_EQ(wrong.at("status"), Value("disproven"));
  }
}
TEST(Translation, UnmodeledFlagsAndUndefinedArithmeticNeverProve) {
  auto target = Target::native();
  EXPECT_EQ(checkIR(target, "add i64", "add nsw i64").at("status"), Value("unsupported"));
  auto fast = checkIR(target, "fadd float", "fadd fast float", Array{"add", a, b},
                      {{Type::F32, Type::F32}, Type::F32});
  EXPECT_EQ(fast.at("status"), Value("unsupported"));
  auto unsafe = checkIR(target, "add i64", "udiv i64");
  EXPECT_NE(unsafe.at("status"), Value("proven"));
  auto trap = checkIR(target, "add i64 %1, %2", "udiv i64 %1, 0");
  EXPECT_EQ(trap.at("status"), Value("unknown"));
  EXPECT_TRUE(trap.find("unresolved_input"));
}
// Input to this test-only emitter is GraphC's ordinary verified IR. Change
// only the final artifact. No test links or executes the altered bytes.
Value checkMachine(const Target &target, std::string before = {}, std::string after = {},
                   Value body = Array{"add", a, b},
                   Signature sig = {{Type::I64, Type::I64}, Type::I64}) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(subject, sig, body));
  Engine engine(store, tx.preview());
  registerSemantics(engine);
  engine.define(
      "llvm_ir", "test_ir", target.identity(),
      [&](Context &ctx, NodeID id, const Value &) { return testIR(ctx, id, target); });
  engine.define("compile", "test_object", Array{target.identity(), before, after},
                [&](Context &ctx, NodeID id, const Value &) {
                  auto ir = ctx.query("llvm_ir", id);
                  if (before == "truncate")
                    return emitObject(ir, id, target).substr(0, 7);
                  if (!before.empty()) {
                    auto at = ir.find(before);
                    if (at == std::string::npos)
                      throw Error("test", "instruction missing from compiler output");
                    ir.replace(at, before.size(), after);
                  }
                  return emitObject(ir, id, target);
                });
  detail::registerTranslation(engine, target, {});
  auto proof =
      decode(engine.run("validate_translation", subject, Object{{"stage", "backend"}}).bytes);
  EXPECT_EQ(engine.events("jit_link"), 0u);
  EXPECT_EQ(proof.at("checks").array()[0].at("status"), Value("proven"));
  EXPECT_EQ(proof.at("checks").array().size(), 2u);
  return proof;
}

TEST(Translation, ChecksLocalByteStackAtTheObjectBoundary) {
  Signature sig{{Type::I64}, Type::I64};
  sig.effects.memory = true;
  auto target = Target::forTriple("x86_64-pc-linux-gnu", 5);
  auto body = localByteBody();
  EXPECT_EQ(checkMachine(target, {}, {}, body, sig).at("status"), Value("proven"));
  EXPECT_EQ(checkMachine(target, "store i8 65", "store i8 67", body, sig).at("status"),
            Value("unknown"));
}

TEST(Translation, InductionRequiresInitiationStepGuardAndExit) {
  Value body = Array{"fold", 65536, a, 17, Array{"add", Array{"local", 0}, b}};
  for (auto &triple : Target::triples()) {
    auto target = Target::forTriple(triple.string(), 2);
    EXPECT_EQ(checkIR(target, {}, {}, body).at("status"), Value("proven"));
    for (auto [before, after] :
         {std::pair{"[ 17,", "[ 18,"}, std::pair{"add i64", "sub i64"},
          std::pair{", 1\n  br label", ", 2\n  br label"}, std::pair{"icmp slt", "icmp sle"},
          std::pair{"65536", "65535"}, std::pair{"ret i64 %15", "ret i64 %14"}}) {
      SCOPED_TRACE(before);
      auto changed = checkIR(target, before, after, body);
      EXPECT_EQ(changed.at("status"), Value("unknown"));
      EXPECT_FALSE(changed.find("counterexample"));
    }
  }
}

TEST(Translation, MachineInductionChecksAllIterationsAfterRegisterAllocation) {
  Value body = Array{"fold", 65536, a, 17, Array{"add", Array{"local", 0}, b}};
  for (auto &triple : Target::triples())
    for (auto opt : {0, 2}) {
      SCOPED_TRACE(triple.string() + std::to_string(opt));
      auto target = Target::forTriple(triple.string(), opt);
      EXPECT_EQ(checkMachine(target, {}, {}, body).at("status"), Value("proven"));
      // The first 1024 concrete iterations look correct. The pilot used
      // for register assignment must not make the modification invisible.
      for (auto [before, after] :
           {std::pair{"%18 = add i64 %15, %2",
                      "%good = icmp ult i64 %14, 1024\n"
                      "  %increment = select i1 %good, i64 %2, i64 0\n"
                      "  %18 = add i64 %15, %increment"},
            std::pair{"[ 17,", "[ 18,"}, std::pair{"icmp slt", "icmp sle"},
            std::pair{", 1\n  br label", ", 2\n  br label"},
            std::pair{"ret i64 %15", "ret i64 %14"}}) {
        SCOPED_TRACE(before);
        auto changed = checkMachine(target, before, after, body);
        EXPECT_EQ(changed.at("failed_stage"), Value("object"));
        EXPECT_EQ(changed.at("status"), Value("unknown"));
        EXPECT_FALSE(changed.find("counterexample"));
      }
    }
}

TEST(Translation, ChecksInductionPrefixAndEveryOutputCase) {
  Signature out{{Type::I64, Type::I64}, Type::I64, {.output = true}};
  Value body =
      Array{"let", Array{"emit_text", "~"},
            Array{"fold", 7, a, 0,
                  Array{"add", Array{"local", 0},
                        Array{"if", Array{"lt", Array{"local", 1}, b},
                              Array{"emit_text", "ON"}, Array{"emit_text", "OFF"}}}}};
  auto target = Target::native();
  for (auto [before, after] :
       {std::pair{"~", "!"}, std::pair{"OFF", "OXY"}, std::pair{"ON", "IN"}}) {
    SCOPED_TRACE(before);
    for (auto &changed : {checkIR(target, before, after, body, out),
                          checkMachine(target, before, after, body, out)}) {
      EXPECT_EQ(changed.at("status"), Value("unknown"));
      EXPECT_EQ(changed.at("obligation"),
                Value(before == std::string("~") ? "control" : "output"));
      EXPECT_FALSE(changed.find("counterexample"));
    }
  }
}

TEST(Translation, FinalObjectMustAgreeEvenWithProvenIR) {
  for (auto &triple : Target::triples())
    for (auto opt : {0, 2}) {
      SCOPED_TRACE(triple.string() + std::to_string(opt));
      auto target = Target::forTriple(triple.string(), opt);
      auto valid = checkMachine(target);
      EXPECT_EQ(valid.at("status"), Value("proven"));
      EXPECT_TRUE(valid.at("machine_code_checked").boolean());
      auto wrong = checkMachine(target, "add i64", "sub i64");
      EXPECT_EQ(wrong.at("status"), Value("disproven"));
      EXPECT_EQ(wrong.at("failed_stage"), Value("object"));
      EXPECT_EQ(wrong.at("reason"), Value("result"));
      EXPECT_TRUE(wrong.find("counterexample"));
      auto truncated = checkMachine(target, "truncate");
      EXPECT_EQ(truncated.at("status"), Value("unsupported"));
      EXPECT_FALSE(truncated.at("machine_code_checked").boolean());
    }
}
TEST(Translation, ByteEffectsCompareObservedContentsAndProveAddressBounds) {
  Signature out{{Type::I64}, Type::I64, {.output = true}};
  Value body = Array{"let", Array{"emit_text", "ABCD"}, a};
  Signature input{{Type::I64}, Type::I64, {.input = true}};
  Value read = Array{"byte", a};
  for (auto &triple : Target::triples()) {
    SCOPED_TRACE(triple.string());
    auto target = Target::forTriple(triple.string());
    // Change the literal without touching the result, the cursor or the
    // guard. A proof about return bits alone would miss this change.
    for (auto &failure : {checkIR(target, "ABCD", "ABXD", body, out),
                          checkMachine(target, "ABCD", "ABXD", body, out)}) {
      ASSERT_EQ(failure.at("status"), Value("disproven"));
      EXPECT_EQ(failure.at("reason"), Value("output_byte"));
      auto &case0 = failure.at("counterexample");
      EXPECT_EQ(case0.at("offset"), Value(2));
      EXPECT_EQ(case0.at("source_byte"), Value(67));
      EXPECT_EQ(case0.at("lowered_byte"), Value(88));
      EXPECT_EQ(case0.at("source"), case0.at("lowered"));
    }
    // A non-strict guard permits a read just past the end. Such a read
    // must not be modeled as a real counterexample from an arbitrary byte.
    for (auto &pending : {checkIR(target, "icmp ult", "icmp ule", read, input),
                          checkMachine(target, "icmp ult", "icmp ule", read, input)}) {
      EXPECT_EQ(pending.at("status"), Value("unknown"));
      ASSERT_TRUE(pending.find("unresolved_input"));
      EXPECT_FALSE(pending.find("counterexample"));
    }
    auto writable = checkIR(target, "private constant", "private global", body, out);
    EXPECT_EQ(writable.at("status"), Value("unsupported"));
  }
}

TEST(Translation, StorageCommandsAndLiteralBytesMustMatchAtBothBoundaries) {
  Signature sig{{Type::bytes()}, Type::I64, {false, false, true}};
  Value length = Array{"length", a};
  Signature make{{}, Type::bytes(), {false, false, true}};
  Value literal = Array{"bytes_literal", "ABCD"};
  auto target = Target::native();
  for (auto check : {checkIR, checkMachine}) {
    // Replace the implicit release with a length command. Both have a
    // four-word request and a single reply, which this code ignores.
    auto missing = check(target, "graphc_memory(ptr %1, i64 3,",
                         "graphc_memory(ptr %1, i64 6,", length, sig);
    EXPECT_EQ(missing.at("status"), Value("unsupported"));
    EXPECT_NE(missing.at("reason").string().find("memory command"), std::string::npos);
    for (auto &pending : {check(target, "store i64 %2,", "store i64 0,", length, sig),
                          check(target, "ABCD", "ABCE", literal, make),
                          check(target, "store i64 0,", "store i64 7,", literal, make)}) {
      EXPECT_EQ(pending.at("status"), Value("unknown"));
      EXPECT_EQ(pending.at("runtime_checked"), Value(false));
      EXPECT_FALSE(pending.find("counterexample"));
    }
  }
}

TEST(Translation, CallFrameAndOperationIdentityMustMatchTheCheckedOrigin) {
  Signature sig{{Type::I64}, Type::I64, {}, {{"log.entry", {{Type::I64}, Type::I64}}}};
  Value body = Array{"external", "log.entry", a};
  auto target = Target::native();
  // Keep the native ABI unchanged, corrupting only the payload passed
  // through the indirect call frame. This must change the observed action.
  for (auto &failure : {checkIR(target, "store i64 %1,", "store i64 7,", body, sig),
                        checkMachine(target, "store i64 %1,", "store i64 7,", body, sig)}) {
    ASSERT_EQ(failure.at("status"), Value("disproven"));
    EXPECT_EQ(failure.at("reason"), Value("external_call"));
    auto &example = failure.at("counterexample");
    EXPECT_EQ(example.at("call_index"), Value(0));
    EXPECT_EQ(example.at("lowered_call").at("words"), Value(Array{7}));
    EXPECT_EQ(example.at("replay").at("calls").array().front().at("args"), Value(Array{0}));
  }
  // An invalid call frame is outside the broker model. It has no assumed
  // return value. The original, unmodified module must pass the IR stage.
  for (auto &failure :
       {checkIR(target, "i64 1, i64 1, ptr", "i64 2, i64 1, ptr", body, sig),
        checkMachine(target, "i64 1, i64 1, ptr", "i64 2, i64 1, ptr", body, sig)}) {
    EXPECT_EQ(failure.at("status"), Value("unsupported"));
    EXPECT_NE(failure.at("reason").string().find("width"), std::string::npos);
  }
  auto before = capabilityKey("log.entry", sig.capabilities.at("log.entry"));
  uint64_t key = 0;
  for (unsigned i = 0; i < 8; ++i)
    key = (key << 8) | before.bytes[i];
  auto changedKey =
      checkIR(target, "store i64 " + std::to_string(std::bit_cast<int64_t>(key)),
              "store i64 0", body, sig);
  EXPECT_EQ(changedKey.at("status"), Value("unknown"));
  EXPECT_TRUE(changedKey.find("unresolved_input"));
}

TEST(Translation, ObjectValidationSeesGuardAndABIChanges) {
  for (auto &triple : Target::triples()) {
    SCOPED_TRACE(triple.string());
    auto target = Target::forTriple(triple.string());
    auto bad =
        checkMachine(target, "graphc_fail(i64 1,", "graphc_fail(i64 2,", Array{"div", a, b});
    ASSERT_EQ(bad.at("status"), Value("disproven"));
    EXPECT_EQ(bad.at("counterexample").at("lowered").at("guard"), Value("assertion"));
    EXPECT_EQ(bad.at("counterexample").at("source").at("guard"), Value("division"));
    auto bridge = checkMachine(target, "zext i1", "sext i1", Array{"not", a},
                               {{Type::Bool}, Type::Bool});
    EXPECT_EQ(bridge.at("status"), Value("disproven"));
  }
}

TEST(Translation, ObjectReviewDistinguishesPartialCoverageAndReproduction) {
  auto other = NodeID::named("unrelated");
  auto expected = hash("blob", "expected"), changed = hash("blob", "changed");
  Report report{Policy::Default, 0, {}, {}, {}, {}};
  report.translations.emplace(subject, expected);
  auto partial = report.reviewedObjects();
  EXPECT_NO_THROW(partial.check(subject, expected));
  EXPECT_NO_THROW(partial.check(other, changed));
  EXPECT_THROW(partial.check(subject, changed), Error);

  report.required = Policy::Release;
  EXPECT_THROW(report.reviewedObjects(), Error);
  report.artifacts = {Object{{"subject", subject.str()}, {"object", changed.hex()}}};
  EXPECT_THROW(report.reviewedObjects(), Error);
  report.artifacts = {Object{{"subject", subject.str()}, {"object", expected.hex()}}};
  auto complete = report.reviewedObjects();
  EXPECT_NO_THROW(complete.check(subject, expected));
  EXPECT_THROW(complete.check(other, changed), Error);
  report.target = subject;
  EXPECT_THROW(report.reviewedObjects(), Error);
}

} // namespace
} // namespace graphc::test
