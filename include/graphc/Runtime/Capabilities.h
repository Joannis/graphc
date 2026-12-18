#pragma once

#include "graphc/Semantics/Function.h"
#include <chrono>

namespace graphc {
// A launcher-only allowlist. Commands and arguments never enter a graph,
// a query key, an object or a worker request.
class CapabilityGrants {
public:
  struct Grant {
    CallInterface interface;
    std::vector<std::string> command;
    size_t maxCalls;
    std::chrono::milliseconds timeout;
  };
  static constexpr std::string_view Format = "graphc.capabilities/1";
  static CapabilityGrants parse(const Value &);
  const Grant &require(std::string_view name, const CallInterface &) const;
  Object describe() const;

private:
  std::map<std::string, Grant, std::less<>> grants;
};

inline constexpr std::string_view ReplayFormat = "graphc.replay/1";
inline constexpr std::string_view BufferedReplayFormat = "graphc.replay/2";
inline constexpr size_t MaxReplayBytes = 256 * 1024;
std::string_view replayFormat(const Capabilities &);
void validateReplay(const Value &replay, const Capabilities &, size_t cases);
Value replayIdentity(const Value &replay);

// Only uncached Engine execution accepts a live grant. Query contexts
// (including tests and publication) can only consume a recording.
struct ExternalCalls {
  const CapabilityGrants *live = nullptr;
  const Value *replay = nullptr;
  Value *recording = nullptr;
  void describe(Object &result) const;
};
} // namespace graphc
