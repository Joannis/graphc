#pragma once

#include "graphc/Semantics/Function.h"
#include <set>

namespace graphc {
inline constexpr std::string_view FlowFormat = "graphc.flow/1";

// Structured authoring forms are elaborated before the canonical graph is
// sealed. Stored bodies use the same expression grammar as hand-written code.
bool structuredBody(const Value &body);
void expandStructured(Value &body, const Value &result);

// Resolve "infer" declarations together to support forward and recursive
// calls. The returned bindings still require the normal checked edit path.
std::vector<Node> inferDeclarations(const Snapshot &draft, const std::set<NodeID> &changed);
} // namespace graphc
