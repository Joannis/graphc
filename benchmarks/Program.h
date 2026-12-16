#pragma once

#include "graphc/Verification/Verification.h"

namespace graphc::benchmark {

// Four obligations exercise a leaf and its direct caller. Keeping these
// fixtures bounded lets us compile graphs larger than the runner's link cap.
struct Program {
  explicit Program(size_t size, std::string shape);

  std::string shape;
  std::vector<NodeID> functions;
  NodeID leaf, caller;
  const NodeID unit = NodeID::named("unit"), integration = NodeID::named("integration");
  const NodeID guarantee = NodeID::named("guarantee"),
               downstream = NodeID::named("downstream");
  size_t size() const { return functions.size() + 4; }
  void create(Transaction &tx) const;
  void mutate(Transaction &tx, std::string_view phase) const;
  std::vector<QueryRequest> requests(std::string_view name) const;

private:
  Value body(size_t index) const;
};
} // namespace graphc::benchmark
