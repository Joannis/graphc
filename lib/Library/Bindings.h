#pragma once
#include "graphc/Verification/Library.h"

namespace graphc::library {
// Preserve published identities when importing an existing package recipe.
// A binding still passes the ordinary record and evidence checks.
struct BindingIDs {
  NodeID capability, specification, applicability, evidence, implementation;
};
std::vector<Node> makeBindings(NodeID subject, const Signature &, const Value &description,
                               std::span<const NodeID> tests, const Node *contract,
                               const BindingIDs *identities);
} // namespace graphc::library
