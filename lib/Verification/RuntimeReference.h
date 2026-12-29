#pragma once
#include "../Semantics/LocalBytes.h"
#include "Symbolic.h"

namespace graphc::detail::symbolic {
struct LoopValidation;
// Instruction-independent reference at the C runtime boundary. During
// translation validation, handles travel as opaque ABI words. Ordinary
// functional proofs continue to use SymbolicArena and its storage model.
class RuntimeReference {
public:
  struct Dispatch {
    NodeID origin;
    uint64_t site, command;
    std::optional<Term> emitted;
  };
  explicit RuntimeReference(Translation &graph, bool localBytes)
      : graph(graph), z(graph.z), localBytes(localBytes) {}
  LoopValidation *loop = nullptr;
  Term iterate(const Expr &, const Terms &, Term &live);
  Term invoke(const Function &, const Terms &, Term &live);
  Term eval(const Expr &, const Terms &, Term &live);
  void enterLocal(const Expr &);
  void releaseLocal(const Expr &, const Type &, const Term &, Term &live);
  Term reply(const Type &, const Term &live);
  static std::string literal(uint64_t kind, std::string_view data);
  // Positions in the common chronological trace. External calls and
  // literal transfers have no graphc_memory dispatch record.
  std::map<size_t, Dispatch> dispatches;
  size_t literals = 0;

private:
  Translation &graph;
  z3::context &z;
  const Function *function = nullptr;
  const Cleanup *plan = nullptr;
  const bool localBytes;
  struct Buffer {
    Term length;
    Terms data;
  };
  struct LocalFrame {
    LocalBytePlan plan;
    std::map<const Expr *, Buffer> buffers;
  };
  LocalFrame *frame = nullptr;
  Term accessLocal(const Expr &, const Terms &, Term &live, Buffer &);
  Term word(uint64_t n) const { return z.bv_val(n, 64); }
  void drop(const Expr *, const Type &, const Term &, Term &);
  Term allocate(const Expr &, const Terms &, Term &, bool recover);
  Term command(const Expr *, unsigned code, Terms, const Type &, Term &live);
};
} // namespace graphc::detail::symbolic
