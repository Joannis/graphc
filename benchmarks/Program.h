#pragma once

#include "graphc/Verification/Verification.h"

namespace graphc::benchmark {

// The main pipeline attaches four obligations to a leaf and its caller.
// The evidence workload exercises every function in shallow call graphs.
struct Program {
  explicit Program(size_t size, std::string shape, bool perFunction = false);

  std::string shape;
  bool perFunction;
  std::vector<NodeID> functions;
  NodeID leaf, caller;
  const NodeID unit = NodeID::named("unit"), integration = NodeID::named("integration");
  const NodeID guarantee = NodeID::named("guarantee"),
               downstream = NodeID::named("downstream");
  size_t subjects() const { return perFunction ? functions.size() : 2; }
  size_t size() const { return functions.size() + subjects() * 2; }
  void create(Transaction &tx, bool named = false) const;
  void mutate(Transaction &tx, std::string_view phase) const;
  std::vector<QueryRequest> requests(std::string_view name) const;

private:
  Value body(size_t index) const;
};
} // namespace graphc::benchmark
