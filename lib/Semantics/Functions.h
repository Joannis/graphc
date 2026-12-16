#pragma once
#include "../Query/Index.h"

namespace graphc::detail {

// For built-in separate compilation only. Every function reads its own
// implementation plus the kind, ABI and effects of each direct call target.
// Tests, contracts, proofs and inlining have different dependency models.
struct FunctionPlan {
  FunctionPlan(Engine &engine, std::string_view name);
  void publish(std::string_view data) const;
  size_t carried() const { return count - work.size(); }

  size_t count = 0;
  bool exact = false;
  std::optional<std::string> previous;
  std::vector<NodeID> work, removed;

private:
  ResultIndex index;
  std::optional<Digest> key;
  bool reuseParent(const Snapshot &snapshot);
};

} // namespace graphc::detail
