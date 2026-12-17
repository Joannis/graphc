#pragma once
#include "graphc/Graph/Graph.h"

namespace graphc {
inline constexpr size_t MaxExpressionDepth = 48;
inline constexpr size_t MaxExpressionOperations = 4096;

// The keys are paths in one view. The values identify occurrences across views.
using ExpressionIDs = std::map<std::string, NodeID, std::less<>>;
ExpressionIDs expressionIDs(const Node &function);
Node withExpressionIDs(const Node &function, const ExpressionIDs &ids);
// Assign identities to an edited function. When supplied, edits are disjoint
// paths into the original function, outside of which the tree is unchanged.
Node trackExpressions(const Node &before, const Node &after,
                      std::span<const std::string> edits = {});
} // namespace graphc
