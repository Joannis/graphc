#include "../Query/Index.h"
#include "WebAssembly.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Lowering/Compiler.h"
#include "graphc/Lowering/Tensor.h"
#include <algorithm>
#include <array>
#include <llvm/AsmParser/Parser.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>

namespace graphc {
namespace {
constexpr std::array<std::string_view, 3> Triples{
    "aarch64-unknown-linux-gnu", "arm64-apple-macosx14.0.0", "x86_64-pc-linux-gnu"};

const std::string &hostTriple() {
  static const std::string host = [] {
    llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
#ifdef __APPLE__
    // Pin the deployment platform instead of inferring it from the Darwin version.
    triple.setOSName("macosx14.0.0");
#endif
    return triple.str();
  }();
  return host;
}

std::unique_ptr<llvm::TargetMachine> machine(const Target &target) {
  static std::once_flag initialized;
  std::call_once(initialized, [] {
    LLVMInitializeAArch64TargetInfo();
    LLVMInitializeX86TargetInfo();
    LLVMInitializeAArch64Target();
    LLVMInitializeX86Target();
    LLVMInitializeAArch64TargetMC();
    LLVMInitializeX86TargetMC();
    LLVMInitializeAArch64AsmPrinter();
    LLVMInitializeX86AsmPrinter();
  });
  llvm::Triple triple(target.triple);
  std::string diagnostics;
  auto *backend = llvm::TargetRegistry::lookupTarget(triple, diagnostics);
  if (!backend)
    throw Error("target", diagnostics);
  auto level =
      target.optimization == 0 ? llvm::CodeGenOptLevel::None : llvm::CodeGenOptLevel::Default;
  std::unique_ptr<llvm::TargetMachine> result(
      backend->createTargetMachine(triple, target.cpu, target.features, llvm::TargetOptions{},
                                   llvm::Reloc::PIC_, std::nullopt, level));
  if (!result)
    throw Error("target", "cannot create LLVM target machine");
  return result;
}

const auto &baselines() {
  static const auto targets = [] {
    std::map<std::string, Target, std::less<>> result;
    for (auto triple : Triples) {
      Target target{std::string(triple), "generic", "", "", 0};
      target.layout = machine(target)->createDataLayout().getStringRepresentation();
      result.emplace(triple, std::move(target));
    }
    return result;
  }();
  return targets;
}
} // namespace

Array Target::triples() { return Array(Triples.begin(), Triples.end()); }

Target Target::forTriple(std::string_view triple, unsigned optimization) {
  if (optimization != 0 && optimization != 2)
    throw Error("options", "machine code optimization must be 0 or 2");
  auto entry = baselines().find(triple);
  if (entry == baselines().end())
    throw Error("target", "unsupported target triple, see graphc version");
  auto target = entry->second;
  target.optimization = optimization;
  return target;
}

Target Target::native(unsigned optimization) { return forTriple(hostTriple(), optimization); }

bool Target::isNative() const { return triple == hostTriple(); }

void Target::validate() const {
  if (*this != forTriple(triple, optimization))
    throw Error("target", "expected the baseline CPU, features and data layout");
}
Value Target::identity() const {
  return Object{{"triple", triple},
                {"cpu", cpu},
                {"features", features},
                {"layout", layout},
                {"optimization", optimization},
                {"llvm", LLVM_VERSION_STRING},
                {"mlir", LLVM_VERSION_STRING},
                {"relocation", "pic"},
                {"abi", 11},
                {"inline", false},
                {"lto", false}};
}

std::string emitObject(std::string_view text, NodeID id, const Target &target) {
  target.validate();
  llvm::SMDiagnostic diag;
  llvm::LLVMContext ctx;
  auto module = llvm::parseAssemblyString(llvm::StringRef(text), diag, ctx);
  if (!module)
    throw Error("llvm_ir", diag.getMessage().str(), id.str());
  auto backend = machine(target);
  if (module->getTargetTriple() != backend->getTargetTriple() ||
      module->getDataLayout() != backend->createDataLayout())
    throw Error("target", "incompatible target triple or data layout", id.str());
  std::string diagnostics;
  llvm::raw_string_ostream os(diagnostics);
  if (llvm::verifyModule(*module, &os))
    throw Error("llvm_ir", diagnostics, id.str());
  llvm::SmallVector<char, 0> bytes;
  llvm::raw_svector_ostream stream(bytes);
  llvm::legacy::PassManager passes;
  if (backend->addPassesToEmitFile(passes, stream, nullptr, llvm::CodeGenFileType::ObjectFile,
                                   false))
    throw Error("target", "cannot emit native object", id.str());
  passes.run(*module);
  return std::string(bytes.begin(), bytes.end());
}

void registerCompiler(Engine &engine, const Target &target) {
  target.validate();
  registerSemantics(engine);
  registerAccelerator(engine);
  tensor::registerLayout(engine);
  detail::registerWebAssembly(engine, target.optimization);
  engine.define("mlir", GRAPHC_MLIR_VERSION,
                Object{{"mlir", LLVM_VERSION_STRING}, {"abi", 11}},
                [](Context &ctx, NodeID id, const Value &) {
                  return materialize(Function::deserialize(ctx.query("type_check", id)));
                });
  engine.define("llvm_ir", GRAPHC_IR_VERSION, target.identity(),
                [target](Context &ctx, NodeID id, const Value &) {
                  return lowerMLIR(ctx.query("mlir", id), id, target);
                });
  engine.define("compile", GRAPHC_OBJECT_VERSION, target.identity(),
                [target](Context &ctx, NodeID id, const Value &) {
                  return emitObject(ctx.query("llvm_ir", id), id, target);
                });
  detail::ResultIndex::enable(
      engine, "objects", "5",
      {"type_layout", "constant_value", "type_check", "mlir", "llvm_ir", "compile"});
  engine.define(
      "reproduce", "1-" GRAPHC_MLIR_VERSION GRAPHC_IR_VERSION GRAPHC_OBJECT_VERSION,
      target.identity(), [target](Context &ctx, NodeID id, const Value &) {
        auto original = ctx.query("compile", id);
        auto function = Function::deserialize(ctx.query("type_check", id));
        // New compiler contexts, no reuse of IR or machine code for the replica.
        auto ir = lowerMLIR(materialize(function), id, target);
        ctx.event("reproduction_compile");
        auto replica = emitObject(ir, id, target);
        if (replica != original)
          throw Error("nonreproducible", "fresh object differs from the original", id.str());
        return encode(Object{{"status", "passed"}, {"object", hash("blob", original).hex()}});
      });
}
} // namespace graphc
