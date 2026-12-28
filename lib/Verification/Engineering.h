#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc::detail::engineering {
Value environment(const Target &, const Runner &, CacheMode);
void registerQueries(Engine &, const Target &, const Runner &);
Value check(Engine &, const EngineeringBudget &);
} // namespace graphc::detail::engineering
