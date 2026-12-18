#pragma once

#include "Bounds.h"
#include <set>

namespace graphc::library {

Node program(const Snapshot &, NodeID entry, std::span<const NodeID> subjects,
             const Value &request);
Object stageRequirements(const Value &request);
void deferBounds(Object &requirements);
Object connection(Engine &, const Entry &from, const Entry &to);
bool requiresLifetimeCheck(const Entry &, const Value &request);
std::optional<Object> nativeOwnership(const Snapshot &, NodeID entry, const Value &request,
                                      std::span<const Match> calls);
Value evidencePin(const Snapshot &, const graphc::Evidence &);
Value selectionStep(Engine &, const Match &, const Value &request, bool needsContract);
Node programContract(NodeID entry, const Signature &, const Value &request,
                     const std::set<NodeID> &premises, const std::set<NodeID> &expanded);
Object validateSelection(Engine &, const Node &manifest);

} // namespace graphc::library
