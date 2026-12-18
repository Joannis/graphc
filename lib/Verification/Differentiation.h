#pragma once
#include "graphc/Verification/Library.h"

namespace graphc::detail {
void registerDifferentiation(Engine &);
Value differentiationRequest(const Value &);
std::vector<Node> derivatives(NodeID, const Value &request, const std::string &artifact);
} // namespace graphc::detail
