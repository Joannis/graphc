#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc::detail {
void checkAnalyses(Engine &, Report &);
void registerAdequacy(Engine &, SolverOptions);
void registerCertificates(Engine &);
void registerDistributed(Engine &);
void registerCrashConsistency(Engine &);
void registerTemporal(Engine &, SolverOptions);
void registerTranslation(Engine &, const Target &, SolverOptions);
void registerInvariants(Engine &, SolverOptions);
} // namespace graphc::detail
