#include "../Query/Index.h"
#include "FrameSIMD.h"
#include "Materialize.h"
#include "WebAssembly.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Lowering/Compiler.h"
#include "graphc/Lowering/Tensor.h"
#include <algorithm>
#include <array>
#include <llvm/ADT/StringMap.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>

namespace graphc {
namespace {
constexpr std::array<std::string_view, 5> Triples{
    "aarch64-unknown-linux-gnu", "arm64-apple-ios17.0.0", "arm64-apple-ios17.0.0-simulator",
    "arm64-apple-macosx14.0.0", "x86_64-pc-linux-gnu"};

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
  if (optimization != 0 && (optimization < 2 || optimization > 6))
    throw Error("options", "unsupported CPU optimization profile");
  auto entry = baselines().find(triple);
  if (entry == baselines().end())
    throw Error("target", "unsupported target triple, see graphc version");
  auto target = entry->second;
  if (optimization == 4 || optimization == 6) {
    if (triple != hostTriple())
      throw Error("target", "host optimization cannot cross-compile");
    static const auto host = [] {
      std::map<std::string, bool> flags;
      for (auto &entry : llvm::sys::getHostCPUFeatures())
        flags.emplace(entry.getKey().str(), entry.getValue());
      std::string features;
      for (const auto &[name, enabled] : flags) {
        if (!features.empty())
          features += ",";
        features += (enabled ? "+" : "-") + name;
      }
      return std::pair{llvm::sys::getHostCPUName().str(), features};
    }();
    target.cpu = host.first;
    target.features = host.second;
  }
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
                {"inline", "graphc.wrapper/1"},
                {"lto", false}};
}

static std::string generate(std::string_view text, NodeID id, const Target &target,
                            Object *report) {
  detail::FrameSIMD simd;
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
  if (target.optimization >= 3) {
    if (auto *fail = module->getFunction("graphc_fail")) {
      fail->addFnAttr(llvm::Attribute::NoReturn);
      fail->addFnAttr(llvm::Attribute::Cold);
    }
    // The isolated worker has no ambient libc symbol resolution.
    for (auto &fn : *module)
      if (!fn.isDeclaration())
        fn.addFnAttr("no-builtins");
    llvm::PipelineTuningOptions tuning;
    tuning.LoopVectorization = true;
    tuning.SLPVectorization = true;
    llvm::PassBuilder builder(backend.get(), tuning);
    llvm::LoopAnalysisManager loops;
    llvm::FunctionAnalysisManager functions;
    llvm::CGSCCAnalysisManager scc;
    llvm::ModuleAnalysisManager modules;
    builder.registerModuleAnalyses(modules);
    builder.registerCGSCCAnalyses(scc);
    builder.registerFunctionAnalyses(functions);
    builder.registerLoopAnalyses(loops);
    builder.crossRegisterProxies(loops, functions, scc, modules);
    auto *frame = module->getFunction(frameSymbol(id));
    auto *scalar = module->getFunction(symbol(id));
    if (frame && scalar && !scalar->isDeclaration()) {
      // Only host profiles include detected CPU features. Keep portable
      // frames within the x86-64 SSE2 or AArch64 Advanced SIMD baseline.
      llvm::StringRef features(target.features);
      simd.width = features.contains("+avx512f,") ? 512
                   : features.contains("+avx2,")  ? 256
                                                  : 128;
      simd.run(*frame, *scalar, functions);
    }
    auto pipeline = builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O3);
    pipeline.run(*module, modules);
    if (llvm::verifyModule(*module, &os))
      throw Error("llvm_ir", diagnostics, id.str());
  }
  if (report) {
    Object operations;
    std::map<std::string, unsigned> counts;
    if (auto *frame = module->getFunction(frameSymbol(id)))
      for (auto &block : *frame)
        for (auto &inst : block)
          if (auto *type = llvm::dyn_cast<llvm::FixedVectorType>(inst.getType()))
            ++counts[std::string(inst.getOpcodeName()) + "x" +
                     std::to_string(type->getNumElements())];
    for (auto &[key, count] : counts)
      operations.emplace(key, count);
    *report = {{"format", "graphc.simd/1"},
               {"cpu", target.cpu},
               {"max_bits", simd.width},
               {"packed_lanes", simd.lanes},
               {"groups", simd.groups},
               {"result_slots", simd.outputs},
               {"selection", simd.groups               ? "packed"
                             : target.optimization < 3 ? "disabled"
                                                       : "fallback"},
               {"optimized_vector_ir", std::move(operations)}};
  }
  llvm::SmallVector<char, 0> bytes;
  llvm::raw_svector_ostream stream(bytes);
  llvm::legacy::PassManager passes;
  if (backend->addPassesToEmitFile(passes, stream, nullptr, llvm::CodeGenFileType::ObjectFile,
                                   false))
    throw Error("target", "cannot emit native object", id.str());
  passes.run(*module);
  return std::string(bytes.begin(), bytes.end());
}

std::string emitObject(std::string_view text, NodeID id, const Target &target) {
  return generate(text, id, target, nullptr);
}

void registerCompiler(Engine &engine, const Target &target) {
  target.validate();
  registerSemantics(engine);
  registerAccelerator(engine);
  tensor::registerLayout(engine);
  detail::registerWebAssembly(engine, target.optimization);
  engine.define(
      "mlir", GRAPHC_MLIR_VERSION,
      Object{{"mlir", LLVM_VERSION_STRING}, {"abi", 11}, {"inline", "graphc.wrapper/1"}},
      [](Context &ctx, NodeID id, const Value &) { return detail::checkedModule(ctx, id); });
  const bool localByteBuffers = target.optimization == 5 || target.optimization == 6;
  if (target.optimization >= 3)
    engine.define("runtime_mlir", GRAPHC_MLIR_VERSION, target.identity(),
                  [localByteBuffers](Context &ctx, NodeID id, const Value &) {
                    return detail::runtimeModule(ctx, id, localByteBuffers);
                  });
  engine.define("llvm_ir", GRAPHC_IR_VERSION, target.identity(),
                [target](Context &ctx, NodeID id, const Value &) {
                  return lowerMLIR(
                      ctx.query(target.optimization >= 3 ? "runtime_mlir" : "mlir", id), id,
                      target);
                });
  engine.define("compile", GRAPHC_OBJECT_VERSION, target.identity(),
                [target](Context &ctx, NodeID id, const Value &) {
                  return emitObject(ctx.query("llvm_ir", id), id, target);
                });
  engine.define("simd", "1-" GRAPHC_OBJECT_VERSION, target.identity(),
                [target](Context &ctx, NodeID id, const Value &) {
                  Object report;
                  auto bytes = generate(ctx.query("llvm_ir", id), id, target, &report);
                  report["object"] = hash("blob", bytes).hex();
                  return encode(report);
                });
  if (target.optimization < 3)
    detail::ResultIndex::enable(
        engine, "objects", "6",
        {"type_layout", "constant_value", "type_check", "mlir", "llvm_ir", "compile"});
  engine.define(
      "reproduce", "1-" GRAPHC_MLIR_VERSION GRAPHC_IR_VERSION GRAPHC_OBJECT_VERSION,
      target.identity(), [target, localByteBuffers](Context &ctx, NodeID id, const Value &) {
        auto original = ctx.query("compile", id);
        // New compiler contexts, no reuse of IR or machine code for the replica.
        auto ir = lowerMLIR(target.optimization >= 3
                                ? detail::runtimeModule(ctx, id, localByteBuffers)
                                : detail::checkedModule(ctx, id),
                            id, target);
        ctx.event("reproduction_compile");
        auto replica = emitObject(ir, id, target);
        if (replica != original)
          throw Error("nonreproducible", "fresh object differs from the original", id.str());
        return encode(Object{{"status", "passed"}, {"object", hash("blob", original).hex()}});
      });
}
} // namespace graphc
