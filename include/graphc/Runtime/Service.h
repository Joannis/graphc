#pragma once

#include "graphc/Runtime/Executable.h"
#include "graphc/Semantics/Function.h"

namespace graphc {
inline constexpr std::string_view ServiceFormat = "graphc.service/1";
inline constexpr int DefaultStepMs = 1000;
inline constexpr int DefaultConnectionMs = 10000;
inline constexpr int DefaultHandshakeMs = 5000;
inline constexpr int MaxServiceSeedJSON = 1024 * 1024;
inline constexpr int MaxServiceTimeoutMs = 60000;
inline constexpr int MaxConnectionSteps = 4096;
inline constexpr int MaxServiceConnections = 1000000000;
inline constexpr int MaxServiceBacklog = 1024;
inline constexpr int MaxConcurrentPeers = 4096;
inline constexpr int MaxServiceWorkers = 16;
inline constexpr int DefaultServiceBufferBytes = 64 * 1024 * 1024;
inline constexpr int MaxServiceBufferBytes = 1024 * 1024 * 1024;
inline constexpr int DefaultShutdownMs = 5000;

// An ordinary deterministic graph step. Only a separately launched service
// interprets its returned action and holds live sockets. State is either
// inline (returned alongside the action) or a mutable collection parameter.
Signature serviceSignature(const Type &state = Type::I64, bool memory = true);
NativeExecutable linkService(const Snapshot &, NodeID entry,
                             std::span<const CompiledUnit> units,
                             const std::filesystem::path &destination,
                             size_t memoryBytes = DefaultMemoryBytes,
                             Object *receipt = nullptr);
} // namespace graphc
