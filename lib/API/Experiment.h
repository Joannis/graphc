#pragma once
#include "graphc/API/Session.h"

namespace graphc::api {
Value evaluateExperiment(Store &, const Snapshot &, const SessionOptions &,
                         const EngineeringBudget &, std::optional<NodeID>, InvocationControl);
} // namespace graphc::api
