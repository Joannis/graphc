#pragma once

#include "graphc/Semantics/Function.h"

namespace graphc::detail {
inline SemanticRead semanticRead(const Node &node) {
  return {node.kind, node.payload, node.dependencies, node.revision};
}

// Each reference in a type declaration is below a constructor, and each
// constructor consumes at least one level of the expanded descriptor.
// Enforce bounds before descending, even on malicious cycles or wide DAGs.
// The memo is local to this root and never hides a read in another query.
template <class Read> Type resolveLayout(NodeID root, const Read &read) {
  std::map<NodeID, std::optional<Type>> seen;
  auto visit = [&](auto &&self, NodeID id, size_t depth) -> Type {
    auto [it, first] = seen.try_emplace(id);
    if (!first) {
      if (!it->second)
        throw Error("type", "recursive by-value layout", id.str());
      return *it->second;
    }
    // A loan can add a level around the root. Bound distinct declarations
    // independently of the expanded byte cost charged by Type.
    if (depth > MaxTypeDepth + 1 || seen.size() > 1 + MaxTypeDepth * MaxSlots)
      throw Error("limit", "shared type expansion exceeds structural limits", id.str());
    try {
      it->second = TypeDefinition::read(
          read(id), [&](NodeID child) { return self(self, child, depth + 1); });
      return *it->second;
    } catch (const Error &e) {
      throw e.atNode(id.str());
    }
  };
  return visit(visit, root, 0);
}
} // namespace graphc::detail
