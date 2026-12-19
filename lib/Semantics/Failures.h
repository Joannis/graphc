#pragma once

#include "graphc/Semantics/Function.h"

namespace graphc::detail {
// Check every path from a fallible call to a handler or compatible return.
void checkFailures(const Function &fn, const Value &source, bool wrapper = false);
} // namespace graphc::detail
