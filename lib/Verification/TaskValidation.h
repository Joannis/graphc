#pragma once
#include "graphc/Semantics/Tasks.h"

namespace graphc::detail {
// Check the actual dispatch table against the typed sequential reference.
// The worker and the standalone scheduler both consume this lowered plan.
void validateTaskSchedule(const Function &, const Value &declaration, const Value &schedule);
} // namespace graphc::detail
