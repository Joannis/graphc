#pragma once
#include "ByteEffects.h"

namespace graphc::detail::symbolic {
// A cut in a single traversal. Prove initiation and preservation against
// the actual incoming edges. The arbitrary index and state are never a
// concrete execution witness.
struct LoopValidation {
  NodeID function;
  const Expr &expr;
  z3::context &z;
  bool rotated = false;
  int64_t pc = -1;
  Term zero = z.bv_val(0, 64);
  Term count = zero, index = slots::boundedWord<MaxIterations>(z, "iteration_index");
  Term initial = zero, carried = zero, next = zero;
  Term prefix = z.bv_val(0, 16);
  Term initialLength = zero, initialByte = z.bv_val(0, 8);
  Term before = zero, previous = z.bv_const("iteration_prior_byte", 8);
  Term enter = z.bool_val(false), back = enter, entered = enter, observedBack = enter;
  Term bad = enter;
  Terms updates, outputCases;
  bool modeled = false;

  LoopValidation(NodeID function, const Expr &expr, z3::context &z)
      : function(function), expr(expr), z(z) {}
  static const Expr *select(const Function &);
  uint64_t limit() const {
    return expr.op == Op::Each ? static_cast<uint64_t>(MaxIterations) : expr.number;
  }
  void arrive(const Term &path, bool again, const Term &position,
              std::optional<ByteEffects> &);
  Term difference() const {
    if (!modeled)
      throw Error("unsupported", "missing loop induction point");
    return bad || enter != entered || back != observedBack;
  }
};
} // namespace graphc::detail::symbolic
