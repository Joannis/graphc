#include "MLIR.h"
#include <bit>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/TargetParser/Triple.h>
#include <mlir/Conversion/ArithToLLVM/ArithToLLVM.h>
#include <mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h>
#include <mlir/Conversion/FuncToLLVM/ConvertFuncToLLVMPass.h>
#include <mlir/Conversion/ReconcileUnrealizedCasts/ReconcileUnrealizedCasts.h>
#include <mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h>
#include <mlir/Dialect/LLVMIR/LLVMDialect.h>
#include <mlir/Parser/Parser.h>
#include <mlir/Pass/Pass.h>
#include <mlir/Pass/PassManager.h>
#include <mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h>
#include <mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h>
#include <mlir/Target/LLVMIR/Export.h>

namespace graphc {
namespace {
int64_t uuidWord(NodeID id, size_t offset) {
  uint64_t bits = 0;
  for (size_t i = 0; i < 8; ++i)
    bits = (bits << 8) | id.bytes[offset + i];
  return std::bit_cast<int64_t>(bits);
}

void lowerGuards(mlir::ModuleOp module) {
  llvm::SmallVector<sem::GuardOp> guards;
  module.walk([&](sem::GuardOp op) { guards.push_back(op); });
  if (guards.empty())
    return;
  if (module.lookupSymbol("graphc_fail"))
    throw Error("mlir", "graphc_fail is a reserved symbol");
  mlir::OpBuilder b(module.getContext());
  b.setInsertionPointToStart(module.getBody());
  auto i64 = b.getI64Type();
  auto fail = mlir::func::FuncOp::create(b, module.getLoc(), "graphc_fail",
                                         b.getFunctionType({i64, i64, i64, i64}, {}));
  fail.setPrivate();
  for (auto op : guards) {
    auto loc = op.getLoc();
    auto id = NodeID::parse(op.getNode());
    int64_t code = op.getReason() == "division"     ? 1
                   : op.getReason() == "assertion"  ? 2
                   : op.getReason() == "depth"      ? 3
                   : op.getReason() == "bounds"     ? 4
                   : op.getReason() == "variant"    ? 5
                   : op.getReason() == "byte_range" ? 6
                                                    : 7;
    b.setInsertionPoint(op);
    auto one = mlir::arith::ConstantIntOp::create(b, loc, 1, 1);
    auto failed = mlir::arith::XOrIOp::create(b, loc, op.getCondition(), one);
    auto branch = mlir::scf::IfOp::create(b, loc, failed, false);
    b.setInsertionPointToStart(branch.thenBlock());
    llvm::SmallVector<mlir::Value> args;
    for (auto word :
         {code, uuidWord(id, 0), uuidWord(id, 8), static_cast<int64_t>(op.getSite())})
      args.push_back(mlir::arith::ConstantIntOp::create(b, loc, word, 64));
    mlir::func::CallOp::create(b, loc, fail, args);
    op.erase();
  }
}
} // namespace

std::string lowerMLIR(std::string_view text, NodeID id, const Target &target,
                      bool printLLVMDialect) {
  target.validate();
  detail::Session session;
  session.context.loadDialect<mlir::LLVM::LLVMDialect>();
  mlir::registerBuiltinDialectTranslation(session.context);
  mlir::registerLLVMDialectTranslation(session.context);
  auto module =
      mlir::parseSourceString<mlir::ModuleOp>(llvm::StringRef(text), &session.context);
  if (!module || mlir::failed(mlir::verify(*module)))
    throw Error("mlir", session.diagnostics, id.str());
  lowerGuards(*module);
  mlir::PassManager pm(&session.context);
  pm.enableVerifier(true);
  pm.addPass(mlir::createSCFToControlFlowPass());
  pm.addPass(mlir::createArithToLLVMConversionPass());
  pm.addPass(mlir::createConvertControlFlowToLLVMPass());
  pm.addPass(mlir::createConvertFuncToLLVMPass());
  pm.addPass(mlir::createReconcileUnrealizedCastsPass());
  if (mlir::failed(pm.run(*module)))
    throw Error("lowering", session.diagnostics, id.str());
  if (printLLVMDialect)
    return session.checkedText(*module, id);
  llvm::LLVMContext ctx;
  auto ir = mlir::translateModuleToLLVMIR(*module, ctx, symbol(id));
  if (!ir)
    throw Error("llvm_ir", session.diagnostics, id.str());
  ir->setTargetTriple(llvm::Triple(target.triple));
  ir->setDataLayout(target.layout);
  ir->setSourceFileName("graphc-" + id.str());
  for (auto &fn : *ir)
    if (!fn.isDeclaration())
      fn.addFnAttr("graphc.node", id.str());
  std::string result;
  llvm::raw_string_ostream os(result);
  if (llvm::verifyModule(*ir, &os))
    throw Error("llvm_ir", result, id.str());
  ir->print(os, nullptr);
  return result;
}
} // namespace graphc
