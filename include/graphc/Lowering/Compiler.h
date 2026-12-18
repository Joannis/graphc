#pragma once

#include "graphc/Semantics/Function.h"

namespace graphc {
struct Target {
  std::string triple;
  std::string cpu;
  std::string features;
  std::string layout;
  unsigned optimization = 0;
  bool operator==(const Target &) const = default;
  Value identity() const;
  // Only baseline CPUs and fixed platform ABIs are exposed to graph clients.
  static Array triples();
  static Target forTriple(std::string_view triple, unsigned optimization = 0);
  static Target native(unsigned optimization = 0);
  bool isNative() const;
  void validate() const;
};

std::string symbol(NodeID id);
std::string entrySymbol(NodeID id);
std::string taskSymbol(NodeID group, NodeID target);
std::string frameSymbol(NodeID id);
std::string inputSymbol(NodeID id);
std::string hostSymbol(NodeID id, bool framed, Effects effects);

// Registers type_check -> mlir -> llvm_ir -> compile. Compile returns target
// relocatable bytes for one function, without importing callee implementations.
void registerCompiler(Engine &engine, const Target &target);

struct CompiledUnit {
  NodeID id;
  Digest digest;
  std::string object;
  uint64_t size = object.size();
};
enum class UnitOutput { Object, DigestOnly };
// A selected root includes its implementation closure. Omitting it selects
// every function. DigestOnly returns sizes and identities with empty object fields.
// Results always use logical ID order.
std::vector<CompiledUnit> compileUnits(Engine &engine, std::optional<NodeID> root = {},
                                       unsigned jobs = 1,
                                       UnitOutput output = UnitOutput::Object);

// Exposed for graph-opt and structural compiler tests.
std::string materialize(const Function &function);
std::string lowerMLIR(std::string_view module, NodeID id, const Target &target,
                      bool printLLVMDialect = false);
std::string emitObject(std::string_view llvmIR, NodeID id, const Target &target);
} // namespace graphc
