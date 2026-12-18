#pragma once

#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <compare>
#include <span>

namespace graphc::packages {

// Identity includes build metadata. SemVer precedence ignores it.
struct Version {
  uint32_t major = 0, minor = 0, patch = 0;
  std::string prerelease, build;
  static Version parse(std::string_view text);
  std::string str() const;
  bool operator==(const Version &) const = default;
  std::strong_ordering precedence(const Version &) const;
};

class Range {
public:
  static Range parse(std::string_view text);
  const std::string &str() const { return expression; }
  bool matches(const Version &) const;

private:
  struct Comparator {
    std::string op;
    Version version;
    bool matches(const Version &) const;
  };
  std::string expression;
  std::vector<std::vector<Comparator>> alternatives;
};

struct Manifest {
  static constexpr std::string_view Format = "graphc.package/1";
  static constexpr std::string_view NativeFormat = "graphc.package/2";
  static constexpr std::string_view TransportFormat = "graphc.package/3";
  static constexpr std::string_view TypedOptionsFormat = "graphc.package/4";
  static constexpr std::string_view ForwardingFormat = "graphc.package/5";
  std::string name;
  Version version;
  std::optional<NodeID> module;
  std::map<std::string, Range, std::less<>> dependencies;
  // A portable contract contains no adapter paths or grants.
  Value native{};
  Value transport{};
  // Graph-only wrappers may forward one direct dependency's native ABI.
  std::string nativeDependency{};
  static Manifest parse(const Value &);
  bool hasTypedOptions() const;
  Value value() const;
};

// A release pins the exact artifact, including metadata and expression IDs.
// No source locations, trust decisions or compiler artifacts are portable.
struct Release {
  Manifest manifest;
  Digest digest;
  static Release parse(const Value &);
  Value value() const;
};

struct Lockfile {
  static constexpr std::string_view Format = "graphc.lock/1";
  Manifest root;
  std::map<std::string, Release, std::less<>> packages;
  static Lockfile parse(const Value &);
  Value value() const;
  Digest digest() const;
  // Check closure, declared ranges, identities and cycles, even offline.
  void validate() const;
};

void validateCatalog(std::span<const Release> catalog);

// Deterministic highest-first backtracking, one release per name.
// Passing a lock requires that exact complete solution in the trusted catalog.
Lockfile resolve(const Manifest &, std::span<const Release> catalog,
                 const Lockfile *locked = nullptr);
} // namespace graphc::packages
