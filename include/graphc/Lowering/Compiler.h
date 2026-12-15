#pragma once

#include "graphc/Semantics/Function.h"

namespace graphc {
struct Target {
  std::string triple;
  std::string cpu;
  std::string features;
  std::string layout;
  unsigned optimization;
  Value identity() const;
  static Target native(unsigned optimization = 0);
};

std::string symbol(NodeID id);
std::string entrySymbol(NodeID id);

// Registers type_check -> mlir -> llvm_ir -> compile. Compile returns native
// relocatable bytes for one function, without importing callee implementations.
void registerCompiler(Engine &engine, const Target &target);

// Exposed for graph-opt and structural compiler tests.
std::string materialize(const Function &function);
std::string lowerMLIR(std::string_view module, NodeID id, const Target &target,
                      bool printLLVMDialect = false);
std::string emitObject(std::string_view llvmIR, NodeID id, const Target &target);
} // namespace graphc
