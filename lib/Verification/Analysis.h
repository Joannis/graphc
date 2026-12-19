#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc::detail {
void registerAdequacy(Engine &, SolverOptions);
void registerCrashConsistency(Engine &);
void registerTemporal(Engine &, SolverOptions);
void registerTranslation(Engine &, const Target &, SolverOptions);
void registerInvariants(Engine &, SolverOptions);
} // namespace graphc::detail
