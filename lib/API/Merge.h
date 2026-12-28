#pragma once
#include "graphc/Query/Query.h"
#include <set>

namespace graphc::api {
// Three versions of the same function. The caller validates every candidate
// in the assembled snapshot before staging any part of the merge.
std::optional<Node> mergeFunction(const Node &base, const Node &ours, const Node &theirs,
                                  Array &details, std::set<NodeID> &arithmeticMoves);
// Conservatively reject coordinated edits across interacting bindings.
std::optional<Object> semanticMergeConflict(const Snapshot &base, const Snapshot &ours,
                                            const Snapshot &theirs);
// Only integer add/sub/mul are total. Classification needs resolved layouts.
std::optional<Object> guardedMove(Engine &, NodeID, const std::set<NodeID> &arithmeticMoves);
} // namespace graphc::api
