#pragma once
#include "graphc/Semantics/Function.h"
#include <set>

namespace graphc::detail {
// Pointers refer to the current checked tree only. The compiler recomputes
// this plan on its own tree, so leases and addresses never enter graph data.
struct Cleanup {
  std::set<const Expr *> locals;
  std::vector<size_t> parameters;
};

Cleanup checkOwnership(const Function &, const Value *source = nullptr);
} // namespace graphc::detail
