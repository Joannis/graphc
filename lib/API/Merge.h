#pragma once
#include "graphc/Graph/Graph.h"

namespace graphc::api {
// Three versions of the same function. The caller validates every candidate
// in the assembled snapshot before staging any part of the merge.
std::optional<Node> mergeFunction(const Node &base, const Node &ours, const Node &theirs,
                                  Array &details);
} // namespace graphc::api
