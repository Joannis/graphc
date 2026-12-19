#pragma once
#include "Internal.h"

namespace graphc::api::construction {
size_t bound(const Value &request, std::string_view field, size_t fallback, size_t maximum);

// Search is deliberately outside the verifier. All candidates use the same
// reviewed specification, rule set and entry. Concrete rejection is a hint.
// Only an ordinary verification report can authorize offering the result.
class Search {
public:
  Search(Store &, Engine &, const SessionOptions &, NodeID, const Value &request);
  bool learn(const Evidence &, const Snapshot &);
  bool exhausted() const { return inspected >= candidates || checked >= attempts; }
  bool propose(const Array &changes, std::optional<NodeID> callSummary = {});
  Object response(std::string_view fallback) const;

private:
  struct Refutation {
    NodeID contract;
    Digest revision;
    Array args;
    Expr post;
  };
  bool reject(const Function &, const Snapshot &);
  Store &store;
  Engine &base;
  const SessionOptions &options;
  NodeID entry;
  size_t candidates, attempts;
  size_t inspected = 0, checked = 0, filtered = 0, full = 0;
  std::vector<Refutation> cases;
  Array witnesses, proposal, proofs;
  Value failure, policyFailure;
  std::string snapshot;
};
} // namespace graphc::api::construction
