#pragma once
#include "graphc/Lowering/Compiler.h"
#include <filesystem>

namespace graphc {

// Prefer protected module exports. With no export module, legacy snapshots
// still resolve explicit metadata names, a unique main or a single function.
NodeID selectEntry(const Snapshot &snapshot, std::optional<NodeID> root = {},
                   std::optional<std::string_view> name = {});

// These filesystem and host toolchain operations belong to the trusted caller.
// Pass the object closure produced by compileUnits for the selected entry.
struct NativeExecutable {
  Digest digest;
  uint64_t bytes;
  uint64_t links = 1, hostCompiles = 1;
  uint64_t lookupNanos = 0, hostCompileNanos = 0, linkNanos = 0, materializeNanos = 0;
  bool cached = false, cachedHost = false;
  void describe(Object &) const;
};

// A trusted launcher supplies the local database path and the identity of
// its current policy, evidence and other input pins after normal verification.
struct NativeCacheRequest {
  std::filesystem::path database;
  Digest pins;
  const InvocationControl &invocation;
};
NativeExecutable linkCachedExecutable(const Snapshot &, NodeID entry,
                                      std::span<const CompiledUnit> units,
                                      const std::filesystem::path &destination,
                                      size_t memoryBytes, const NativeCacheRequest &);
inline constexpr std::string_view NativeBuildReceipt = "graphc.native-build/1";
NativeExecutable linkExecutable(const Snapshot &, NodeID entry,
                                std::span<const CompiledUnit> units,
                                const std::filesystem::path &destination,
                                size_t memoryBytes = DefaultMemoryBytes,
                                Object *receipt = nullptr);

// The optional failure handler can be replaced by a host-specific noreturn handler.
std::string cHeader(const Snapshot &, std::span<const CompiledUnit> units);
std::string cHeader(Engine &, std::span<const CompiledUnit> units);
std::string_view cFailureHandler();
std::string cMemoryRuntime();
std::string cType(const Type &);
std::string cFunction(NodeID id);
std::string cExportName(std::string_view label);
} // namespace graphc
