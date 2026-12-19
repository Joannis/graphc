#pragma once
#include "graphc/Verification/Library.h"

namespace graphc::detail::pgo {
inline constexpr std::string_view Format = "graphc.profile/1";
inline constexpr size_t MaxAlternatives = 4;
void registerQueries(Engine &, const Target &, const Runner &, SolverOptions);
Value environment(const Target &, const Runner &);
Node candidate(NodeID subject, const Value &profile, const Value &row, const Value &payload,
               const Signature &sig);
const Value &select(const Value &profile, const Value &policy);
Node resolution(const Value &profile, const Value &policy);
NodeID tunedEntry(NodeID source);
NodeID tuningManifest(NodeID source);
std::optional<Value> consensus(const Array &profiles, const Value &policy);
void checkDecision(const Value &data);
Node tunedFunction(const Value &data, const Value &chosen, const Signature &sig);
std::string validateTuning(Context &, NodeID, const SemanticRead &, const Value &environment);
} // namespace graphc::detail::pgo
