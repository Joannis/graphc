#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc::detail {
inline constexpr size_t FormulaSlots = 65536;
inline constexpr unsigned FormulaDepth = 128;
inline constexpr size_t CongruenceLimit = 64;
inline constexpr size_t IndexInstances = 64;
inline constexpr size_t IndexSlots = 4096;
inline constexpr std::string_view SortedViolationLogic = "QF_BV";

struct Specification {
  Expr pre;
  Expr post;
  bool output = false;
  std::optional<Expr> invariant{};
  bool sharedArena = false;
  std::optional<Function> expansion{};
  // Private to the induction hypothesis. Never inherited by a consumer.
  std::optional<size_t> descent{};
};
// Every listed case must be established independently. A call may use all
// applicable cases, but must be covered by at least one of them.
using Summaries = std::map<NodeID, std::vector<Specification>>;
// Bound all retained cases before building a symbolic formula.
struct SummaryBudget {
  size_t remaining = FormulaSlots;
  Specification read(const Value &contract, const Signature &sig,
                     std::optional<Function> expansion = {});
};
// A contract over an initially empty arena cannot be used as a summary
// in an arbitrary caller or as a pure helper in an equivalence comparison.
bool needsFreshArena(const Function &fn, const Specification &spec);
void requireModeledMemory(const Function &fn, bool fresh = false, bool shared = false,
                          bool inlined = false);
Digest statementHash(const Value &payload);
struct SolverResult {
  Status status;
  Object details;
};
// Without an obligation node, probe a proposed annotation. No witness is
// attached to the graph and a SAT checkpoint need not be reachable.
SolverResult prove(Context &ctx, std::optional<NodeID> obligation, const Function &fn,
                   const Specification &spec, const Summaries &callees,
                   SolverOptions options);
Value solverIdentity(SolverOptions options);
Value smtIdentity();
Object renderSMT(const Function &fn, const Specification &spec, const Summaries &callees);
void registerContracts(Engine &engine, SolverOptions options);
} // namespace graphc::detail
