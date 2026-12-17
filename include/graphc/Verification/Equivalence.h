#pragma once

#include "graphc/Verification/Verification.h"

namespace graphc {
// A contract boundary replaces a function's implementation with its checked
// guarantees. Contracts are resolved separately in their respective snapshots.
struct EquivalenceOptions {
  SolverOptions solver{};
  CacheMode cache = CacheMode::Persistent;
  std::vector<NodeID> leftContracts{}, rightContracts{};
};

struct EquivalenceResult {
  NodeID left, right;
  Status status;
  Object details;
  std::optional<Digest> key{};
  bool reusable = false;
  bool proven() const { return status == Status::Proven; }
  Object value() const;
};

// One pair of immutable views. Comparisons share type checks and checked
// summaries, never mutable graph bindings, solver models or live execution.
class EquivalenceChecker {
public:
  EquivalenceChecker(Store &store, Snapshot left, Snapshot right,
                     EquivalenceOptions options = {});
  ~EquivalenceChecker();
  EquivalenceResult compare(NodeID left, NodeID right, const Value &precondition = true);
  Value statistics(bool verbose = false) const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};
} // namespace graphc
