#pragma once
#include "graphc/Graph/Graph.h"
#include <set>

namespace graphc::detail {
// Changed implementations that can participate in an existing assertion's
// predicate, activation, captured local or loop recurrence.
std::set<NodeID> assertionEdits(const Snapshot &base, const Snapshot &candidate,
                                std::span<const NodeID> changed);
} // namespace graphc::detail
