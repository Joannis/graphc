#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc::detail {
void checkAnalyses(Engine &, Report &);
void checkAnalysis(Engine &, Report &, const AnalysisRule &);
void registerBehavior(Engine &, SolverOptions);
void registerAdequacy(Engine &, SolverOptions);
void registerCertificates(Engine &);
void registerTransactions(Engine &);
void registerDistributed(Engine &);
void registerCrashConsistency(Engine &);
void registerTemporal(Engine &, SolverOptions);
std::string validateProgram(Context &, NodeID, const Target &);
void registerTranslation(Engine &, const Target &, SolverOptions);
void registerInvariants(Engine &, SolverOptions);
} // namespace graphc::detail
