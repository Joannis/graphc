#include "graphc/Lowering/Compiler.h"
#include "graphc/Runtime/Runner.h"
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>

namespace graphc::test {
namespace {
constexpr auto I = Type::I64;
constexpr auto B = Type::Bool;
const auto A = NodeID::named("app"), F = NodeID::named("fn");
const Signature unary{{I}, I};
const Value x = Array{"arg", 0}, y = Array{"arg", 1};
const Runner runner{GRAPHC_RUNNER};

void expectGuard(Engine &engine, NodeID id, const Array &args, std::string_view code,
                 std::string_view path = "") {
  try {
    runner.execute(engine, id, args);
    FAIL() << "expected " << code;
  } catch (const GuardFailure &failure) {
    EXPECT_EQ(failure.node, id.str());
    EXPECT_EQ(failure.code, code);
    ASSERT_TRUE(failure.location);
    EXPECT_EQ(failure.location->path, path);
  }
}

TEST(Semantics, RejectIllTypedOrUnsupportedGraphBeforeLowering) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, x));
  for (const auto &body :
       Array{true, Array{"arg", -1}, Array{"arg", 1}, Array{"eq", x, true},
             Array{"add", x, false}, Array{"add", x}, Array{"call", F.str(), true},
             Array{"if", 1, 2, 3}, Array{"if", true, 1, false}, Array{"assert", 0, x},
             Array{"result"}, Array{"bad"}, Array{}}) {
    tx.put(makeFunction(A, unary, body));
    Engine e(store, tx.preview());
    registerSemantics(e);
    try {
      e.run("type_check", A);
      FAIL();
    } catch (const Error &error) {
      EXPECT_EQ(error.node, A.str());
    }
  }
  tx.put(functionNode(
      A, Object{{"interface", unary.value()}, {"body", x}, {"effects", Array{"time"}}}));
  Engine e(store, tx.preview());
  registerSemantics(e);
  EXPECT_THROW(e.run("type_check", A), Error);
  tx.put(
      Node(A, NodeKind::Function, makeFunction(A, unary, Array{"call", F.str(), x}).payload));
  Engine malformed(store, tx.preview());
  registerSemantics(malformed);
  EXPECT_THROW(malformed.run("type_check", A), Error);
  EXPECT_THROW(unary.validate(Array{false}), Error);
  EXPECT_THROW(unary.validate(Array{}), Error);
  EXPECT_THROW(checkPredicate(Array{"result"}, unary, false), Error);
  EXPECT_THROW(checkPredicate(Array{"call", F.str(), x}, unary, true), Error);
}

TEST(Semantics, OperandDiagnosticsDescribeTypesAndValidLiteralRepairs) {
  const Signature comparison{{Type::I32}, B};
  const Signature branch{{Type::I32}, Type::I32};
  const Value typedOne = Array{"literal", "i32", 1};
  const Value typedI64 = Array{"literal", "i64", 1};
  auto expectError = [&](const Signature &signature, const Value &body,
                         std::string_view message, std::string_view operation) {
    Store store(":memory:");
    auto tx = store.begin();
    tx.put(makeFunction(A, signature, body));
    Engine engine(store, tx.preview());
    registerSemantics(engine);
    try {
      engine.run("type_check", A);
      FAIL() << "expected " << message;
    } catch (const Error &error) {
      EXPECT_EQ(error.code, "type");
      EXPECT_EQ(error.node, A.str());
      EXPECT_EQ(std::string_view(error.what()), message);
      ASSERT_TRUE(error.location);
      EXPECT_EQ(error.location->field, "body");
      EXPECT_EQ(error.location->path, "");
      EXPECT_EQ(error.location->operation, operation);
    }
  };

  expectError(comparison, Array{"eq", x, 1},
              "mismatched operand types for eq: i32 vs i64; use [\"literal\", \"i32\", ...]", "eq");
  expectError(comparison, Array{"eq", 1, x},
              "mismatched operand types for eq: i64 vs i32; use [\"literal\", \"i32\", ...]", "eq");
  expectError(comparison, Array{"eq", x, typedI64},
              "mismatched operand types for eq: i32 vs i64", "eq");
  expectError(comparison, Array{"eq", x, int64_t{1} << 31},
              "mismatched operand types for eq: i32 vs i64", "eq");
  expectError(comparison, Array{"eq", true, 1},
              "mismatched operand types for eq: bool vs i64", "eq");
  expectError(comparison, Array{"and", x, 1},
              "mismatched operand types for and: i32 vs i64", "and");
  expectError(branch, Array{"if", x, typedOne, 2}, "if requires a bool condition, got i32", "if");
  expectError(branch, Array{"if", true, typedOne, 2}, "if branches must match: i32 vs i64", "if");

  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(A, comparison, Array{"eq", x, typedOne}));
  Engine engine(store, tx.preview());
  registerSemantics(engine);
  EXPECT_NO_THROW(engine.run("type_check", A));
}

TEST(Semantics, CountPredicateOperationsIncludingLeavesAndRoot) {
  Value tree = true;
  for (int i = 0; i < 11; ++i)
    tree = Array{"and", tree, tree};
  static_assert(MaxExpressionOperations == 4096);
  Value boundary = Array{"not", tree};
  EXPECT_EQ(checkPredicate(boundary, unary, false).op, Op::Not);
  EXPECT_THROW(checkPredicate(Array{"not", boundary}, unary, false), Error);
}

TEST(Compiler, GraphToVerifiedMLIRLLVMAndNativeObject) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(
      A, unary, Array{"if", Array{"lt", x, 0}, Array{"sub", 0, x}, Array{"div", x, 2}}));
  auto snapshot = tx.commit();
  auto target = Target::native();
  Engine e(store, snapshot);
  registerCompiler(e, target);
  auto object = e.run("compile", A);
  EXPECT_GT(object.bytes.size(), 100u);
  EXPECT_EQ(store.blob(object.output), object.bytes);
  auto mlir = e.run("mlir", A).bytes;
  for (auto part : {"sem.guard", "scf.if", "arith.divsi", "arith.subi"})
    EXPECT_NE(mlir.find(part), std::string::npos) << part;
  EXPECT_NE(mlir.find(A.str()), std::string::npos);
  auto ir = e.run("llvm_ir", A).bytes;
  EXPECT_NE(ir.find("sdiv i64"), std::string::npos);
  EXPECT_NE(ir.find(A.str()), std::string::npos);
  EXPECT_NE(ir.find(target.triple), std::string::npos);
  Engine warm(store, snapshot);
  registerCompiler(warm, target);
  EXPECT_EQ(warm.run("compile", A).bytes, object.bytes);
  for (auto &[key, stats] : warm.statistics())
    EXPECT_EQ(stats.executions, 0u) << key;
  Engine fresh(store, snapshot, CacheMode::Disabled);
  registerCompiler(fresh, target);
  EXPECT_EQ(fresh.run("compile", A).bytes, object.bytes);
  Engine optimized(store, snapshot);
  registerCompiler(optimized, Target::native(2));
  EXPECT_NE(optimized.run("compile", A).identity, object.identity);
  EXPECT_EQ(optimized.stats("compile").executions, 1u);
  EXPECT_EQ(optimized.stats("mlir").executions, 0u);
}

TEST(Compiler, SeparateCompilationUsesCalleeABI) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, Array{"add", x, 1}));
  tx.put(makeFunction(A, unary, Array{"call", F.str(), x}));
  auto run = [&](Snapshot snapshot, int executions) {
    Engine engine(store, snapshot);
    registerCompiler(engine, Target::native());
    engine.run("compile", A);
    engine.run("compile", F);
    EXPECT_EQ(engine.stats("compile").executions, executions);
    if (executions == 1) {
      EXPECT_EQ(engine.stats("compile").executedNodes, (std::vector{F}));
    }
  };
  run(tx.preview(), 2);
  tx.put(makeFunction(F, unary, Array{"add", x, 2}));
  run(tx.preview(), 1);
  tx.put(makeFunction(F, Signature{{B}, I}, Array{"if", x, 1, 0}));
  Engine changed(store, tx.preview());
  registerCompiler(changed, Target::native());
  EXPECT_THROW(changed.run("compile", A), Error);
}

TEST(Compiler, FixedWidthWrapShiftsDivisionAndUnsignedOrdering) {
  Store store(":memory:");
  auto tx = store.begin();
  auto result = Type::record({{"wrap", Type::I8},
                              {"shift", Type::I8},
                              {"sign", Type::U8},
                              {"wide", Type::U32},
                              {"less", B},
                              {"quotient", Type::U64},
                              {"remainder", Type::U64}});
  Value two = Array{"literal", "u64", 2};
  Object fields{{"wrap", Array{"sub", x, Array{"literal", "i8", 1}}},
                {"shift", Array{"lshr", x, Array{"literal", "i8", 9}}},
                {"sign", Array{"ashr", Array{"cast", "u8", x}, Array{"literal", "u8", 9}}},
                {"wide", Array{"cast", "u32", x}},
                {"less", Array{"lt", y, two}},
                {"quotient", Array{"div", y, two}},
                {"remainder", Array{"rem", y, two}}};
  tx.put(makeFunction(F, {{Type::I8, Type::U64}, result}, Array{"record", fields}));
  tx.put(makeFunction(A, {{Type::I16, Type::I16}, Type::I16}, Array{"rem", x, y}));
  Engine engine(store, tx.commit());
  registerCompiler(engine, Target::native(2));
  Value expected =
      Object{{"wrap", 127},   {"shift", 64},           {"sign", 192},   {"wide", 0xffffff80u},
             {"less", false}, {"quotient", INT64_MAX}, {"remainder", 1}};
  EXPECT_EQ(runner.execute(engine, F, {-128, UINT64_MAX}), expected);
  EXPECT_EQ(runner.execute(engine, A, {-7, 3}), Value(-1));
  expectGuard(engine, A, {-32768, -1}, "division");
  expectGuard(engine, A, {1, 0}, "division");
}

TEST(Compiler, FloatToIntegerChecksTruncatedResultAtRepresentableBounds) {
  Store store(":memory:");
  auto tx = store.begin();
  auto pair = [&](NodeID id, Type input, Type a, Type b) {
    auto outputs = Type::record({{"a", a}, {"b", b}});
    Object fields{{"a", Array{"cast", a.value(), x}}, {"b", Array{"cast", b.value(), y}}};
    tx.put(makeFunction(id, {{input, Type::F64}, outputs}, Array{"record", fields}));
  };
  pair(F, Type::F64, Type::I8, Type::U8);
  pair(A, Type::F32, Type::I32, Type::U64);
  Engine engine(store, tx.commit());
  registerCompiler(engine, Target::native(2));
  EXPECT_EQ(runner.execute(engine, F, {-128.75, -0.75}),
            Value(Object{{"a", -128}, {"b", 0}}));
  EXPECT_EQ(runner.execute(engine, F, {127.5, 255.5}), Value(Object{{"a", 127}, {"b", 255}}));
  for (auto bad : {-129.0, 128.0})
    expectGuard(engine, F, {bad, 0.0}, "numeric", "/1/a");
  for (auto bad : {-1.0, 256.0})
    expectGuard(engine, F, {0.0, bad}, "numeric", "/1/b");
  EXPECT_EQ(runner.execute(engine, A, {-0x1p31, std::nextafter(0x1p64, 0.0)}),
            Value(Object{{"a", INT32_MIN}, {"b", UINT64_MAX - 2047}}));
  expectGuard(engine, A, {-0x1.000002p31, 0.0}, "numeric", "/1/a");
  expectGuard(engine, A, {0.0, 0x1p64}, "numeric", "/1/b");
}

TEST(Compiler, CastsRoundDirectlyToTheDestinationPrecision) {
  Store store(":memory:");
  auto tx = store.begin();
  // Just over a binary32 midpoint. Rounding through binary64 loses the low bit.
  constexpr auto input = (UINT64_C(1) << 63) + (UINT64_C(1) << 39) + 1;
  auto result =
      Type::record({{"direct", Type::F32}, {"viaDouble", Type::F32}, {"rounded", Type::F64}});
  Object fields{{"direct", Array{"cast", "f32", x}},
                {"viaDouble", Array{"cast", "f32", Array{"cast", "f64", x}}},
                {"rounded", Array{"cast", "f64", Array{"cast", "f32", y}}}};
  tx.put(makeFunction(F, {{Type::U64, Type::F64}, result}, Array{"record", fields}));
  tx.put(makeFunction(A, {{Type::F32}, Type::array(Type::F32, 2)},
                      Array{"array", x, Array{"literal", "f32", input}}));
  Engine engine(store, tx.commit());
  registerCompiler(engine, Target::native(2));
  EXPECT_EQ(runner.execute(engine, A, {input}), Value(Array{0x1.000002p63, 0x1.000002p63}));
  Value expected = Object{{"direct", 0x1.000002p63},
                          {"viaDouble", 0x1p63},
                          {"rounded", std::numeric_limits<float>::max()}};
  EXPECT_EQ(runner.execute(engine, F, {input, std::nextafter(0x1.ffffffp127, 0.0)}),
            expected);
  expectGuard(engine, F, {input, 0x1.ffffffp127}, "numeric", "/1/rounded/2");
}

TEST(Compiler, FloatRoundingIsPerOperationAcrossTargetsAndCacheModes) {
  Store store(":memory:");
  auto tx = store.begin();
  auto output = Type::record({{"single", Type::F32}, {"twice", Type::F64}});
  Object fields{{"single", Array{"sub", Array{"mul", x, y}, Array{"literal", "f32", 1.0}}},
                {"twice", Array{"sub", Array{"mul", Array{"arg", 2}, Array{"arg", 3}}, 1.0}}};
  tx.put(makeFunction(F, {{Type::F32, Type::F32, Type::F64, Type::F64}, output},
                      Array{"record", fields}));
  tx.put(makeFunction(A, {{Type::F32, Type::F32}, Type::F32}, Array{"div", x, y}));
  auto snapshot = tx.commit();
  // Fusing either multiply and subtract would leave a nonzero residual.
  Array args{1.0 + 0x1p-23, 1.0 - 0x1p-23, 1.0 + 0x1p-52, 1.0 - 0x1p-52};
  Value expected = Object{{"single", 0.0}, {"twice", 0.0}};
  for (auto &triple : Target::triples()) {
    auto target = Target::forTriple(triple.string(), 2);
    Engine engine(store, snapshot);
    registerCompiler(engine, target);
    auto object = engine.run("compile", F).bytes;
    ASSERT_FALSE(object.empty());
    if (!target.isNative())
      continue;
    Engine warm(store, snapshot), fresh(store, snapshot, CacheMode::Disabled);
    registerCompiler(warm, target);
    registerCompiler(fresh, target);
    EXPECT_EQ(runner.execute(warm, F, args), expected);
    EXPECT_EQ(warm.stats("compile").executions, 0u);
    EXPECT_EQ(runner.execute(fresh, F, args), expected);
    EXPECT_EQ(fresh.stats("compile").executions, 1u);
    EXPECT_EQ(runner.execute(engine, A, {0.0, -1.0}), Value(0.0));
    EXPECT_EQ(runner.execute(engine, A, {0x1p-148, 2.0}), Value(0x1p-149));
    expectGuard(engine, A, {1.0, 0.0}, "division");
    expectGuard(engine, A, {std::numeric_limits<float>::max(), 0.5}, "numeric");
  }
}

TEST(Compiler, MixedLaneConcatAndSliceMoveWholeElementsAndClearInactiveTail) {
  Store store(":memory:");
  auto tx = store.begin();
  auto element = Type::result(Type::U8, B);
  auto left = Type::vector(element, 4), right = Type::vector(element, 6);
  tx.put(
      makeFunction(F, {{left, right, I, I}, left},
                   Array{"slice", Array{"concat", x, y}, Array{"arg", 2}, Array{"arg", 3}}));
  Engine engine(store, tx.commit());
  registerCompiler(engine, Target::native());
  std::vector<Array> cases;
  Array expected;
  Array data{Object{{"ok", 255}}, Object{{"error", true}}, Object{{"ok", 7}},
             Object{{"error", false}}};
  for (size_t size = 0; size <= data.size(); ++size)
    for (size_t split = 0; split <= size; ++split)
      for (size_t first = 0; first <= size; ++first)
        for (size_t end = first; end <= size; ++end) {
          auto &args = cases.emplace_back();
          args.emplace_back(Array(data.begin(), data.begin() + split));
          args.emplace_back(Array(data.begin() + split, data.begin() + size));
          args.emplace_back(first);
          args.emplace_back(end - first);
          expected.emplace_back(Array(data.begin() + first, data.begin() + end));
        }
  EXPECT_EQ(runner.executeMany(engine, F, cases), expected);
  expectGuard(engine, F, {data, data, 0, 0}, "capacity", "/1");
  expectGuard(engine, F, {data, Array{}, -1, 0}, "bounds");
  expectGuard(engine, F, {data, Array{}, 1, INT64_MAX}, "bounds");
}

TEST(Compiler, WideSequenceMovesAreBoundedBeforeLowering) {
  Store store(":memory:");
  auto tx = store.begin();
  auto items = Type::vector(Type::U8, 63);
  Signature sig{{items}, items};
  tx.put(makeFunction(F, sig, Array{"slice", x, 31, 32}));
  Engine compiled(store, tx.preview());
  registerCompiler(compiled, Target::native(2));
  Array data;
  for (size_t i = 0; i < items.length(); ++i)
    data.emplace_back(i);
  EXPECT_EQ(runner.execute(compiled, F, {Value(data)}),
            Value(Array(data.begin() + 31, data.end())));

  // A move over 63 elements needs six stages. Two arms of 36 moves fit
  // the slot budget. Adding one more to each arm must fail during checking.
  for (bool concat : {false, true}) {
    Value chain = x;
    for (size_t moves = 1; moves <= 37; ++moves) {
      chain = concat ? Array{"concat", chain, Array{"vector", "u8", 1}}
                     : Array{"slice", chain, 0, 0};
      if (moves < 36)
        continue;
      tx.put(makeFunction(A, sig, Array{"if", true, chain, chain}));
      Engine checked(store, tx.preview());
      registerSemantics(checked);
      if (moves == 36) {
        EXPECT_NO_THROW(checked.run("type_check", A));
      } else {
        try {
          checked.run("type_check", A);
          FAIL() << "expected a slot limit";
        } catch (const Error &error) {
          EXPECT_EQ(error.code, "limit");
        }
      }
    }
  }
}

TEST(Compiler, StringChecksFollowOperandEvaluationAndBounds) {
  Store store(":memory:");
  auto tx = store.begin();
  auto text = Type::string(2);
  auto put = NodeID::named("put");
  tx.put(makeFunction(F, {{text, I}, text}, Array{"append", x, y}));
  tx.put(makeFunction(put, {{text, I}, text}, Array{"put", x, 0, y}));
  tx.put(makeFunction(A, {{I}, I},
                      Array{"capacity", Array{"string", 2, -1, Array{"div", 1, x}}}));
  Engine engine(store, tx.commit());
  registerCompiler(engine, Target::native());
  EXPECT_EQ(runner.execute(engine, F, {"x", 0x1f642}), Value("x🙂"));
  EXPECT_EQ(runner.execute(engine, put, {"🙂", 0x10ffff}), Value("\xf4\x8f\xbf\xbf"));
  for (auto invalid : {-1, 0xd800, 0xdfff, 0x110000})
    expectGuard(engine, F, {"", invalid}, "unicode");
  expectGuard(engine, F, {"ab", -1}, "capacity");
  expectGuard(engine, put, {"", -1}, "bounds");
  expectGuard(engine, put, {"a", -1}, "unicode");
  expectGuard(engine, A, {0}, "division", "/1/3");
  expectGuard(engine, A, {1}, "unicode", "/1");
}

TEST(Compiler, CrossTargetsIsolateObjectsAndReuseMaterializedMLIR) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, Array{"add", x, 1}));
  tx.put(makeFunction(A, unary, Array{"call", F.str(), x}));
  auto snapshot = tx.commit();
  std::set<Digest> identities, outputs;
  for (const auto &name : Target::triples()) {
    auto target = Target::forTriple(name.string(), 2);
    SCOPED_TRACE(target.triple);
    EXPECT_EQ(target.isNative(), target == Target::native(2));
    Engine engine(store, snapshot);
    registerCompiler(engine, target);
    auto result = engine.run("compile", A);
    EXPECT_EQ(engine.stats("mlir").executions, identities.empty() ? 1u : 0u);
    EXPECT_EQ(engine.stats("type_check").executions, identities.empty() ? 1u : 0u);
    EXPECT_EQ(engine.stats("llvm_ir").executions, 1u);
    EXPECT_EQ(engine.stats("compile").executions, 1u);
    EXPECT_TRUE(identities.insert(result.identity).second);
    EXPECT_TRUE(outputs.insert(result.output).second);
    auto parsed = llvm::object::ObjectFile::createObjectFile(
        llvm::MemoryBufferRef(result.bytes, "unit.o"));
    ASSERT_TRUE(static_cast<bool>(parsed)) << llvm::toString(parsed.takeError());
    llvm::Triple triple(target.triple);
    EXPECT_EQ((*parsed)->getArch(), triple.getArch());
    EXPECT_EQ((*parsed)->isMachO(), triple.isOSBinFormatMachO());
    EXPECT_EQ((*parsed)->isELF(), triple.isOSBinFormatELF());
    EXPECT_TRUE((*parsed)->isRelocatableObject());

    Engine warm(store, snapshot);
    registerCompiler(warm, target);
    EXPECT_EQ(warm.run("compile", A).bytes, result.bytes);
    EXPECT_EQ(warm.stats("compile").executions, 0u);
    Engine fresh(store, snapshot, CacheMode::Disabled);
    registerCompiler(fresh, target);
    EXPECT_EQ(fresh.run("compile", A).bytes, result.bytes);
    if (!target.isNative()) {
      try {
        Runner{"absent-worker"}.execute(engine, A, {41});
        FAIL();
      } catch (const Error &e) {
        EXPECT_EQ(e.code, "target");
        EXPECT_EQ(e.node, A.str());
      }
    }
  }
  EXPECT_EQ(outputs.size(), Target::triples().size());
}

TEST(Compiler, SymbolHexFormatting) {
  constexpr std::string_view prefix = "graphc_fn_";
  for (const auto label : {"", "a", "test-function", "with-dashes"}) {
    const auto id = NodeID::named(label);
    const auto rendered = symbol(id);
    ASSERT_EQ(rendered.size(), prefix.size() + 2 * id.bytes.size());
    ASSERT_TRUE(rendered.starts_with(prefix));
    auto canonical = id.str();
    std::erase(canonical, '-');
    EXPECT_EQ(std::string_view(rendered).substr(prefix.size()), canonical);
  }
  const auto group = NodeID::named("group");
  const auto id = NodeID::named("target");
  EXPECT_NE(symbol(group), symbol(id));
  EXPECT_EQ(entrySymbol(id), "entry_" + symbol(id));
  EXPECT_EQ(taskSymbol(group, id), "task_" + symbol(group) + "_" + symbol(id));
  EXPECT_EQ(frameSymbol(id), "frame_" + symbol(id));
  EXPECT_EQ(inputSymbol(id), "input_" + symbol(id));
}

TEST(Compiler, SymbolHexFormatting) {
  constexpr std::string_view prefix = "graphc_fn_";
  for (const auto label : {"", "a", "test-function", "with-dashes"}) {
    const auto id = NodeID::named(label);
    const auto rendered = symbol(id);
    ASSERT_EQ(rendered.size(), prefix.size() + 2 * id.bytes.size());
    ASSERT_TRUE(rendered.starts_with(prefix));
    auto canonical = id.str();
    std::erase(canonical, '-');
    EXPECT_EQ(std::string_view(rendered).substr(prefix.size()), canonical);
  }
  const auto group = NodeID::named("group");
  const auto id = NodeID::named("target");
  EXPECT_NE(symbol(group), symbol(id));
  EXPECT_EQ(entrySymbol(id), "entry_" + symbol(id));
  EXPECT_EQ(taskSymbol(group, id), "task_" + symbol(group) + "_" + symbol(id));
  EXPECT_EQ(frameSymbol(id), "frame_" + symbol(id));
  EXPECT_EQ(inputSymbol(id), "input_" + symbol(id));
}

TEST(Compiler, RejectUnsupportedTargetOptionsBeforeLLVM) {
  EXPECT_THROW(Target::forTriple(""), Error);
  EXPECT_THROW(Target::forTriple("x86_64-pc-linux-gnu-extra"), Error);
  EXPECT_THROW(Target::native(3), Error);
  Store store(":memory:");
  Engine engine(store, store.head());
  for (auto field : {&Target::cpu, &Target::triple, &Target::features, &Target::layout}) {
    auto bad = Target::native();
    bad.*field = "invalid";
    EXPECT_THROW(registerCompiler(engine, bad), Error);
    EXPECT_THROW(lowerMLIR("module {}", A, bad), Error);
    EXPECT_THROW(emitObject("", A, bad), Error);
  }
  EXPECT_TRUE(engine.statistics().empty());
}
TEST(Semantics, DiagnosticMessagesShowTypesAndLiteralHints) {
  Store store(":memory:");
  auto tx = store.begin();
  const Signature diagnostic{{Type::I32}, B};

  // Test 1: Binary comparison type mismatch shows both types
  tx.put(makeFunction(A, diagnostic, Array{"eq", x, 1}));
  Engine e(store, tx.preview());
  registerSemantics(e);
  try {
    e.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_NE(msg.find("mismatched operand types for eq"), std::string::npos);
    EXPECT_NE(msg.find("i32"), std::string::npos);
    EXPECT_NE(msg.find("i64"), std::string::npos);
  }

  // Test 2: Split if-branch diagnostics show condition type and branch types
  tx.put(makeFunction(A, diagnostic, Array{"if", x, 1, 2}));
  Engine e2(store, tx.preview());
  registerSemantics(e2);
  try {
    e2.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_NE(msg.find("if requires a bool condition"), std::string::npos);
    EXPECT_NE(msg.find("i32"), std::string::npos);
  }

  tx.put(makeFunction(A, diagnostic, Array{"if", true, Array{"literal", "i32", 1}, 2}));
  Engine e3(store, tx.preview());
  registerSemantics(e3);
  try {
    e3.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_NE(msg.find("if branches must match"), std::string::npos);
    EXPECT_NE(msg.find("i64"), std::string::npos);
  }

  // Test 3: Literal hint appears only for bare int64_t operands
  tx.put(makeFunction(A, diagnostic, Array{"eq", x, 1}));
  Engine e4(store, tx.preview());
  registerSemantics(e4);
  try {
    e4.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_NE(msg.find("use [\"literal\", \"i32\","), std::string::npos);
  }

  tx.put(makeFunction(A, diagnostic, Array{"eq", 1, x}));
  Engine e5(store, tx.preview());
  registerSemantics(e5);
  try {
    e5.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_NE(msg.find("use [\"literal\", \"i32\","), std::string::npos);
  }

  // Test 4: No literal hint when both operands are typed (not bare int64_t)
  tx.put(makeFunction(A, diagnostic, Array{"eq", Array{"literal", "i32", 1}, Array{"literal", "i64", 1}}));
  Engine e6(store, tx.preview());
  registerSemantics(e6);
  try {
    e6.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_NE(msg.find("mismatched operand types for eq"), std::string::npos);
    EXPECT_EQ(msg.find("use [\"literal\","), std::string::npos);
  }

  // Test 5: An explicit i64 operand should keep its declared type
  tx.put(makeFunction(A, diagnostic, Array{"eq", x, Array{"literal", "i64", 1}}));
  Engine e7(store, tx.preview());
  registerSemantics(e7);
  try {
    e7.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_NE(msg.find("mismatched operand types for eq"), std::string::npos);
    EXPECT_EQ(msg.find("use [\"literal\","), std::string::npos);
  }

  // Test 6: No hint for out-of-range bare literal (2147483648 vs i32)
  tx.put(makeFunction(A, diagnostic, Array{"eq", x, 2147483648LL}));
  Engine e8(store, tx.preview());
  registerSemantics(e8);
  try {
    e8.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_NE(msg.find("mismatched operand types for eq"), std::string::npos);
    EXPECT_EQ(msg.find("use [\"literal\","), std::string::npos);
  }

  // Test 7: No hint for non-comparison ops (and with i32 and bare 1)
  tx.put(makeFunction(A, diagnostic, Array{"and", x, 1}));
  Engine e9(store, tx.preview());
  registerSemantics(e9);
  try {
    e9.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_EQ(msg.find("use [\"literal\","), std::string::npos);
  }

  // Test 8: No hint for non-comparison ops (add with i32 and bare 1)
  tx.put(makeFunction(A, diagnostic, Array{"add", x, 1}));
  Engine e10(store, tx.preview());
  registerSemantics(e10);
  try {
    e10.run("type_check", A);
    FAIL();
  } catch (const Error &error) {
    std::string msg = error.what();
    EXPECT_EQ(msg.find("use [\"literal\","), std::string::npos);
  }
}

} // namespace
} // namespace graphc::test
