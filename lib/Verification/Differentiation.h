#pragma once
#include "graphc/Verification/Library.h"

namespace graphc::detail {
struct ReversePlan {
  Signature sig;
  Value body;
  Object sources;
  Object tape;
};
ReversePlan reversePlan(Context &, NodeID, bool vjp);
std::string_view differentiationQuery(const Value &request);
void registerDifferentiation(Engine &);
Value differentiationRequest(const Value &);
Value derivationParameters(const Value &request);
std::vector<Node> derivatives(NodeID, const Value &request, const std::string &artifact);
} // namespace graphc::detail
