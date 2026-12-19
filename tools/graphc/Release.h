#pragma once
#include "graphc/API/Release.h"
#include "graphc/Cache/Attestation.h"

namespace graphc::release {
using Path = std::filesystem::path;
Value command(int argc, char **argv);

// Opening the signed descriptor authenticates a claim. Checking its
// contents also requires reconstructing the plan on the receiving node.
struct Bundle {
  Digest id, issuer, batch, review;
  Value manifest;
  static Bundle open(const Path &, Digest id, Digest issuer);
  Object describe() const;
  NodeID entry() const;
  void checkEnvironment(const SessionOptions &) const;
  void check(const Plan &) const;
};
// Use an empty, isolated store per installation. The caller publishes
// nothing from this store until verified installation has completed.
Object install(const Bundle &, const Path &, Store &, const SessionOptions &, bool audit,
               bool verbose);
Plan checkInstalled(Engine &, const SessionOptions &, const Bundle &);
} // namespace graphc::release
