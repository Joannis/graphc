#include "graphc/Lowering/Compiler.h"
#include "graphc/Runtime/Runner.h"
#include <gtest/gtest.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>

namespace graphc::test {
namespace {
constexpr auto I = Type::I64;
constexpr auto B = Type::Bool;
const auto A = NodeID::named("app"), F = NodeID::named("fn");
const Signature unary{{I}, I};
const Value x = Array{"arg", 0};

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
  EXPECT_EQ(outputs.size(), 3u);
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
} // namespace
} // namespace graphc::test
