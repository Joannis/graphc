#pragma once
#include "graphc/Graph/Graph.h"

namespace graphc::detail {
// Binding notes include user metadata and, for edited functions, occurrence
// IDs. Validate the same envelope on full and partial reads of a binding.
struct BindingData {
  Value metadata;
  std::vector<NodeID> expressionIDs;
};

NodeID initialExpressionID(NodeID owner, Digest revision, size_t ordinal);
bool isInitialSequence(NodeID owner, Digest revision, std::span<const NodeID> ids);
BindingData readBinding(NodeID id, Digest revision, Value binding);
} // namespace graphc::detail
