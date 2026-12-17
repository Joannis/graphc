#pragma once
#include "graphc/Verification/Verification.h"
#include <set>

namespace graphc::detail {
// Changed implementations that can participate in an existing assertion's
// predicate, activation, captured local or loop recurrence.
std::set<NodeID> assertionEdits(const Snapshot &base, const Snapshot &candidate,
                                std::span<const NodeID> changed, Store *cache);
void authorizeEdit(const Snapshot &base, const Snapshot &candidate, Access access,
                   Store *cache);
} // namespace graphc::detail
