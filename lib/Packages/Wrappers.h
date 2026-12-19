#pragma once
#include "graphc/Semantics/Function.h"

namespace graphc::packages::internal {
// The launcher supplies trusted object code. These checks cover the typed
// boundary and every dispatch site. Descriptions of C behavior remain claims.
void checkWrappers(const Object &operations);
void checkTransportWrappers(const Value &wrappers);

struct WrapperSites {
  std::map<std::string, NodeID> functions;
  void check(const Node &, const Signature &, const std::string &operation,
             const Value &declaration);
};
} // namespace graphc::packages::internal
