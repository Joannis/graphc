#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc::detail {
void registerAdequacy(Engine &, SolverOptions);
void registerInvariants(Engine &, SolverOptions);
} // namespace graphc::detail
