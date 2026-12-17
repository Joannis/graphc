#pragma once
#include "graphc/Semantics/Module.h"
#include <functional>
#include <set>

namespace graphc::detail {
// Stop at dependency exports. Caller separately validates every external edge.
std::set<NodeID> componentMembers(const Snapshot &, const Module &,
                                  const std::function<bool(NodeID)> &local);
} // namespace graphc::detail
