#pragma once

#include "graphc/Runtime/Executable.h"

namespace graphc::packages {
inline constexpr std::string_view NativeABI = "graphc.native/1";
inline constexpr std::string_view NativeLinks = "graphc.native-links/1";
inline constexpr std::string_view NativeResolution = "graphc.native-resolution/1";
inline constexpr unsigned MaxNativeResources = 64;

// The portable token is meaningful only in the invocation that issued it.
Type nativeHandle();
void validateNativeContract(const Value &);

// A process-provider grant cannot satisfy an installed native ABI.
void checkProviderExecution(const Snapshot &, NodeID entry);

struct NativeBuild {
  NativeExecutable executable;
  Object resolution;
};

// Only a trusted launcher may supply links. Check package ownership against
// the complete source snapshot even when compiling a projected module.
NativeBuild linkNative(const Snapshot &source, const Snapshot &program, NodeID entry,
                       std::span<const CompiledUnit> units, const Target &target,
                       const Value &links, const std::filesystem::path &destination,
                       bool service = false, size_t memoryBytes = DefaultMemoryBytes);
} // namespace graphc::packages
