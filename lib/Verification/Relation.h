#pragma once
#include "Solver.h"

namespace graphc::detail {
inline constexpr size_t MaxSharedCalls = 64;
inline constexpr size_t MaxSubproofs = 32;

struct Closure {
  Digest digest, implementation;
  int64_t depth;
  bool storage;
};

struct Program {
  std::map<NodeID, Function> functions;
  std::map<NodeID, Closure> closures;
  Summaries summaries;
};

SolverResult comparePrograms(Context &, const Program &left, NodeID before,
                             const Program &right, NodeID after, const Expr &precondition,
                             SolverOptions);
SolverResult compareStorage(Context &, const Program &left, NodeID before,
                            const Program &right, NodeID after, SolverOptions,
                            const std::function<Status(NodeID)> &proveCallee);
} // namespace graphc::detail
