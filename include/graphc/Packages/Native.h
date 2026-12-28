#pragma once

#include "graphc/Runtime/Executable.h"
#include <chrono>
#include <functional>

namespace graphc::packages {
inline constexpr std::string_view NativeABI = "graphc.native/1";
inline constexpr std::string_view BufferedNativeABI = "graphc.native/2";
inline bool isNativeABI(const Value &abi) {
  return abi == NativeABI || abi == BufferedNativeABI;
}
inline constexpr std::string_view NativeLinks = "graphc.native-links/1";
inline constexpr std::string_view NativeResolution = "graphc.native-resolution/1";
inline constexpr std::string_view TransportABI = "graphc.transport/1";
inline constexpr std::string_view ServiceLinks = "graphc.native-links/2";
inline constexpr std::string_view ServiceResolution = "graphc.native-resolution/2";
inline constexpr std::string_view TypedOptionsResolution = "graphc.native-resolution/3";
inline constexpr std::string_view ResourceLinks = "graphc.resource-links/1";
inline constexpr std::string_view ResourceProtocol = "graphc.resource/1";
inline constexpr std::string_view ResourceResolution = "graphc.resource-resolution/1";
inline constexpr unsigned MaxNativeResources = 64;
inline constexpr unsigned MaxNativeOptions = 64;

// The portable token is meaningful only in the invocation that issued it.
Type nativeHandle();
struct Installation;
inline constexpr std::string_view Obligations = "graphc.obligations/1";
inline constexpr std::string_view ClassifiedObligations = "graphc.obligations/2";
// Merge or validate only the public boundaries reachable from entry.
Value bindClassifications(const Snapshot &, const Installation *, NodeID entry,
                          const Value &policy);
void checkStateClassification(const Value &policy);
inline constexpr std::string_view ObligationLinks = "graphc.obligation-links/1";
inline constexpr std::string_view ApprovedResolution = "graphc.obligation-resolution/2";
Digest obligationDigest(const Value &);
void validateOperation(const Value &, const CallInterface &);
Object checkObligations(Engine &, NodeID, const Value &, Array &outstanding,
                        const Snapshot *source = nullptr);
bool checkApplicationResources(const Snapshot &, const Installation &, NodeID entry,
                               bool service, Object *operations = nullptr,
                               bool requirePinnedSites = false);
// Triples that can host an adapter. iOS only receives static libraries.
Array adapterTargets();
void validateNativeContract(const Value &);
void validateTransportContract(const Value &);

// A process-provider grant cannot satisfy an installed native ABI.
void checkProviderExecution(const Snapshot &, NodeID entry);

// Live observations require a supervisor launch. Graph queries can only
// prepare a pinned replay or validate the launcher's existing evidence.
Object adapterPlan(Engine &, NodeID test);
Object adapterTrust(Engine &, const Value &resolution, const Value &policy = {});
Object probeAdapters(Engine &, const Value &resolution, const NativeExecutable &,
                     const std::filesystem::path &program, const Value &request,
                     std::chrono::milliseconds timeout);

using Probe = std::function<void(const Value &, const NativeExecutable &,
                                 const std::filesystem::path &)>;
struct NativeBuild {
  NativeExecutable executable;
  Object resolution, trust;
};

// Only a trusted launcher may supply links. Check package ownership against
// the complete source snapshot even when compiling a projected module.
NativeBuild linkNative(const Snapshot &source, Engine &engine, NodeID entry,
                       std::span<const CompiledUnit> units, const Target &target,
                       const Value &links, const std::filesystem::path &destination,
                       bool service = false, size_t memoryBytes = DefaultMemoryBytes,
                       bool application = false, const Value *policy = nullptr,
                       const Value &adapterPolicy = {}, const Probe &probe = {},
                       Object *linkReceipt = nullptr);
} // namespace graphc::packages
