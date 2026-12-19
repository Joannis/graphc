#include "WebAssembly.h"
#include <llvm/AsmParser/Parser.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <mutex>

namespace graphc::detail {
namespace {
constexpr auto Triple = "wasm32-unknown-unknown";
constexpr auto Features = "+bulk-memory,+nontrapping-fptoint";

std::unique_ptr<llvm::TargetMachine> machine(unsigned optimization) {
  static std::once_flag initialized;
  std::call_once(initialized, [] {
    LLVMInitializeWebAssemblyTargetInfo();
    LLVMInitializeWebAssemblyTarget();
    LLVMInitializeWebAssemblyTargetMC();
    LLVMInitializeWebAssemblyAsmPrinter();
  });
  llvm::Triple triple(Triple);
  std::string diagnostics;
  auto *backend = llvm::TargetRegistry::lookupTarget(triple, diagnostics);
  if (!backend)
    throw Error("target", diagnostics);
  auto level = optimization ? llvm::CodeGenOptLevel::Default : llvm::CodeGenOptLevel::None;
  std::unique_ptr<llvm::TargetMachine> target(
      backend->createTargetMachine(triple, "generic", Features, llvm::TargetOptions{},
                                   llvm::Reloc::Static, std::nullopt, level));
  if (!target)
    throw Error("target", "cannot create WebAssembly target");
  return target;
}

std::string emit(llvm::Module &module, llvm::TargetMachine &target, NodeID id) {
  std::string diagnostics;
  llvm::raw_string_ostream os(diagnostics);
  if (llvm::verifyModule(module, &os))
    throw Error("llvm_ir", diagnostics, id.str());
  llvm::SmallVector<char, 0> bytes;
  llvm::raw_svector_ostream stream(bytes);
  llvm::legacy::PassManager passes;
  if (target.addPassesToEmitFile(passes, stream, nullptr, llvm::CodeGenFileType::ObjectFile,
                                 false))
    throw Error("wasm", "cannot emit WebAssembly object", id.str());
  passes.run(module);
  return std::string(bytes.begin(), bytes.end());
}

std::string object(Context &ctx, NodeID id, unsigned optimization) {
  auto sig = readSignature(ctx, id, true);
  if (sig.effects.memory || !sig.capabilities.empty())
    throw Error("wasm", "browser modules require inline values and no host calls", id.str());
  auto target = machine(optimization);
  auto layout = target->createDataLayout();
  auto text = lowerForLayout(ctx.query("mlir", id), id, Triple,
                             layout.getStringRepresentation(), false);
  llvm::LLVMContext context;
  llvm::SMDiagnostic diag;
  auto module = llvm::parseAssemblyString(text, diag, context);
  if (!module)
    throw Error("llvm_ir", diag.getMessage().str(), id.str());
  return emit(*module, *target, id);
}

// Normalize both GraphC entry ABIs to one browser frame. Pointers are
// wasm32 offsets. Every graph slot and every byte count remains a full i64.
std::string bridge(Context &ctx, NodeID id, unsigned optimization) {
  auto sig = readSignature(ctx, id, true);
  auto target = machine(optimization);
  llvm::LLVMContext context;
  llvm::Module module("graphc-browser", context);
  module.setTargetTriple(llvm::Triple(Triple));
  module.setDataLayout(target->createDataLayout());
  llvm::IRBuilder<> b(context);
  auto *word = b.getInt64Ty();
  auto *ptr = b.getPtrTy();
  auto *unit = b.getVoidTy();
  auto *statusType = llvm::ArrayType::get(word, 4);
  auto *status =
      new llvm::GlobalVariable(module, statusType, false, llvm::GlobalValue::ExternalLinkage,
                               llvm::ConstantAggregateZero::get(statusType), "graphc_status");
  status->setAlignment(llvm::Align(8));
  auto *failure =
      llvm::Function::Create(llvm::FunctionType::get(unit, {word, word, word, word}, false),
                             llvm::GlobalValue::ExternalLinkage, "graphc_fail", module);
  failure->addFnAttr(llvm::Attribute::NoReturn);
  b.SetInsertPoint(llvm::BasicBlock::Create(context, "failed", failure));
  for (unsigned i = 0; i < 4; ++i)
    b.CreateStore(failure->getArg(i), b.CreateGEP(word, status, b.getInt32(i)), true);
  b.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(&module, llvm::Intrinsic::trap));
  b.CreateUnreachable();

  auto *run = llvm::Function::Create(
      llvm::FunctionType::get(unit, {ptr, ptr, ptr, word, ptr, word, ptr}, false),
      llvm::GlobalValue::ExternalLinkage, "graphc_run", module);
  b.SetInsertPoint(llvm::BasicBlock::Create(context, "entry", run));
  auto name = hostSymbol(id, sig.framed(), sig.effects);
  if (sig.framed()) {
    llvm::SmallVector<llvm::Value *> args{run->getArg(0), run->getArg(1)};
    if (sig.effects.input)
      args.append({run->getArg(2), run->getArg(3)});
    if (sig.effects.output)
      args.append({run->getArg(4), run->getArg(5), run->getArg(6)});
    llvm::SmallVector<llvm::Type *> types;
    for (auto *v : args)
      types.push_back(v->getType());
    b.CreateCall(
        module.getOrInsertFunction(name, llvm::FunctionType::get(unit, types, false)), args);
  } else {
    llvm::SmallVector<llvm::Type *> types(MaxParameters, word);
    llvm::SmallVector<llvm::Value *> args(MaxParameters, b.getInt64(0));
    for (unsigned i = 0; i < sig.parameters.size(); ++i)
      args[i] = b.CreateLoad(word, b.CreateGEP(word, run->getArg(0), b.getInt32(i)));
    auto *result = b.CreateCall(
        module.getOrInsertFunction(name, llvm::FunctionType::get(word, types, false)), args);
    b.CreateStore(result, run->getArg(1));
  }
  b.CreateRetVoid();
  return emit(module, *target, id);
}
} // namespace

void registerWebAssembly(Engine &engine, unsigned optimization) {
  Object env{{"triple", Triple},
             {"features", Features},
             {"llvm", LLVM_VERSION_STRING},
             {"optimization", optimization},
             {"abi", 1}};
  engine.define("wasm_object", GRAPHC_WASM_VERSION, env,
                [optimization](Context &ctx, NodeID id, const Value &) {
                  return object(ctx, id, optimization);
                });
  engine.define("wasm_bridge", GRAPHC_WASM_VERSION, env,
                [optimization](Context &ctx, NodeID id, const Value &) {
                  return bridge(ctx, id, optimization);
                });
}
} // namespace graphc::detail
