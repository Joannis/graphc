#pragma once
#include "graphc/Semantics/Function.h"
#include <algorithm>

namespace graphc::api {
// A call consumes a frame when reached. Include both branches in the bound.
// Bound every path that could traverse the new edge. Existing paths outside
// that slice are unaffected. A cycle in either direction prevents this bound.
class CallPaths {
public:
  CallPaths(const Snapshot &snapshot, bool reverse) : snapshot(snapshot), reverse(reverse) {}

  int64_t longest(NodeID node, int64_t live = 0) {
    auto [slot, fresh] = depths.emplace(node, 0);
    if (!fresh && !slot->second)
      throw Error("depth", "cannot bound a recursive path through the new call", node.str());
    if (live >= MaxCallDepth)
      throw Error("depth", "call path exceeds 256 frames", node.str());
    if (!fresh)
      return slot->second;
    const auto &edges = reverse ? snapshot.incoming(node) : snapshot.at(node).dependencies;
    int64_t length = 1;
    for (const auto &edge : edges)
      if (edge.kind == DependencyKind::Implementation &&
          snapshot.at(edge.target).kind == NodeKind::Function)
        length = std::max(length, 1 + longest(edge.target, live + 1));
    slot->second = length;
    return length;
  }

private:
  const Snapshot &snapshot;
  bool reverse;
  std::map<NodeID, int64_t> depths;
};

} // namespace graphc::api
