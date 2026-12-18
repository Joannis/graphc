#pragma once

#include "graphc/Runtime/Executable.h"

namespace graphc::host {
enum class Ownership { Value, Create, Borrow, Release };

struct Import {
  CallInterface signature;
  Ownership ownership;
  std::string resource;
};

struct Binding {
  Import operation;
  std::string adapter, library, version;
  unsigned maxCalls;
};

struct Site {
  NodeID origin;
  size_t site;
  std::string operation;
};

// A checked, invocation-specific linker input. Paths and operator-provided
// options are never copied to the driver or consulted during execution.
struct NativePlan {
  unsigned maxResources;
  std::map<std::string, Binding, std::less<>> bindings;
  std::vector<Site> sites;
  std::vector<std::string> objects;
  std::vector<std::string> libraries;
};

std::string readAdapter(const std::string &path, Digest expected);
NativeExecutable linkBound(const Snapshot &, NodeID entry, std::span<const CompiledUnit>,
                           const NativePlan &, const std::filesystem::path &destination,
                           bool service, size_t memoryBytes);
} // namespace graphc::host
