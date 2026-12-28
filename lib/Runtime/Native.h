#pragma once

#include "graphc/Runtime/Executable.h"
#include <functional>
#include <optional>

namespace graphc::host {
enum class Ownership { Value, Create, Borrow, Release, Retain, Lease, Discard };

struct Import {
  CallInterface signature;
  Ownership ownership;
  std::string resource;
  bool version2;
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

struct Transport {
  std::string capability, library, version;
};

struct NativeOption {
  std::string name, kind;
};

// A checked, invocation-specific linker input. Launch paths and credentials
// never enter the graph, generated source or link receipt.
struct NativePlan {
  unsigned maxResources;
  bool pool = false;
  unsigned deadlineMs = 0;
  std::map<std::string, unsigned> timeouts;
  bool classified = false;
  std::map<std::string, Binding, std::less<>> bindings;
  std::vector<Site> sites;
  std::vector<std::string> objects;
  std::vector<std::string> libraries, libraryDirectories;
  std::vector<NativeOption> options;
  bool hasTypedOptions() const {
    for (auto &option : options)
      if (option.kind != "path")
        return true;
    return false;
  }
  std::optional<Transport> transport;
  // Explicit CLI conformance runs only. Keep the candidate in the
  // private link directory until every requested probe has succeeded.
  std::function<void(const std::filesystem::path &, const NativeExecutable &)> beforePublish;
};
void validateProtocol(const std::string &, Import, const Value &);
void checkLifetimes(const Snapshot &, NodeID, NativePlan &, const Value &protocols,
                    bool service);

std::string readAdapter(const std::string &path, Digest expected);
inline std::string providerSymbol(bool version2, const std::string &adapter) {
  return (version2 ? "graphc_native_2_" : "graphc_native_") + adapter;
}
// Explicit CLI action only. Compile a checked copy with the matching SDK
// headers and return the SHA-256 pin for the operator's link document.
Digest compileAdapter(std::string_view source, const std::filesystem::path &destination,
                      std::span<const std::string> includes, const std::string &symbol,
                      const std::function<void(std::string_view)> &checkImports);
NativeExecutable linkBound(const Snapshot &, NodeID entry, std::span<const CompiledUnit>,
                           const NativePlan &, const std::filesystem::path &destination,
                           bool service, size_t memoryBytes, Object *receipt);
} // namespace graphc::host
