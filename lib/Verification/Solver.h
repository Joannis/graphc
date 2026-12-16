#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc::detail {
struct Specification {
  Expr pre;
  Expr post;
  bool output = false;
  std::optional<Expr> invariant{};
};
Digest statementHash(const Value &payload);
struct SolverResult {
  Status status;
  Object details;
};
SolverResult prove(Context &ctx, NodeID obligation, const Function &fn,
                   const Specification &spec, const std::map<NodeID, Specification> &callees,
                   SolverOptions options);
Value solverIdentity(SolverOptions options);
Value smtIdentity();
Object renderSMT(const Function &fn, const Specification &spec,
                 const std::map<NodeID, Specification> &callees);
void registerContracts(Engine &engine, SolverOptions options);
} // namespace graphc::detail
