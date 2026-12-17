#pragma once

#include "graphc/Packages/Manifest.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Equivalence.h"
#include <functional>
#include <set>

namespace graphc::packages {
inline constexpr size_t MaxArtifactBytes = 16 * 1024 * 1024;
inline constexpr size_t MaxInstallationBytes = 64 * 1024 * 1024;
inline constexpr size_t MaxMembers = 65536;

struct Artifact {
  Release release;
  std::string bytes;
  // Validate encoding and identity. Linking checks the complete closure.
  static Release inspect(std::string_view bytes);
};

// Project the declared library, excluding the implementations of its imports.
// The caller verifies the source graph under its publication policy.
Artifact pack(const Snapshot &, const Manifest &);

struct Library {
  Module api;
  Value metadata;
  Object imports;
  std::set<NodeID> members;
};

struct Installation {
  Lockfile lock;
  std::map<std::string, Library, std::less<>> libraries;
  std::map<NodeID, std::string> owners;
  Object describe() const;
};

NodeID lockID();
// Validate the lock, rederive every artifact digest and check the package
// boundary, including consumers in the application. No files are consulted.
std::optional<Installation> installed(const Snapshot &);

using ReadArtifact = std::function<std::string(Digest)>;

struct UpgradeOptions {
  Runner runner;
  Target target = Target::native();
  CacheMode cache = CacheMode::Persistent;
  EvidencePolicy policy{};
  Access access = Access::Implementation;
  SolverOptions solver{};
  unsigned jobs = 1;
};

struct Plan {
  // A checked fork. No transaction is returned if verification or any
  // equivalence check failed. A successful plan has not advanced a branch.
  std::unique_ptr<Transaction> transaction;
  Object result;
  Digest review;
};

// The caller selects the trusted releases. Independently validate bytes,
// stable interfaces, behavioral compatibility and the full candidate policy.
Plan plan(Store &, const Transaction &, const Lockfile &, const ReadArtifact &,
          const UpgradeOptions &);
} // namespace graphc::packages
