#pragma once

#include "Matching.h"
#include <set>

namespace graphc::library {

Object stageRequirements(const Value &request);
Object connection(Engine &, const Entry &from, const Entry &to);
Value evidencePin(const Snapshot &, const graphc::Evidence &);
Value selectionStep(Engine &, const Match &, const Value &request, bool needsContract);
Node programContract(NodeID entry, const Signature &, const Value &request,
                     const std::set<NodeID> &premises);
void validateSelection(Engine &, const Node &manifest);

} // namespace graphc::library
