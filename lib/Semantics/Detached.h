#pragma once
#include "graphc/Semantics/Function.h"

namespace graphc::detail {
// Explicit bindings for independent checking. No graph lookup or synthesized
// type annotation is available to an untrusted executable description.
struct Bindings {
  std::map<NodeID, Signature> signatures;
  std::map<NodeID, Constant> constants;
  const Signature &signature(NodeID) const;
  const Constant &constant(NodeID) const;
};
Function detached(NodeID, const Value &body, const Bindings &, const Type::Resolver &);
} // namespace graphc::detail
