#pragma once
#include "Ownership.h"
#include "Sites.h"
#include <map>
#include <optional>
#include <vector>

namespace graphc::detail {
constexpr int64_t MaxLocalByteCapacity = 32;
constexpr int64_t MaxLocalByteStorage = 256;
constexpr size_t MaxLocalByteVisits = 8192;

inline bool localByteOperation(Op op) {
  switch (op) {
  case Op::At:
  case Op::Capacity:
  case Op::Clear:
  case Op::Length:
  case Op::Push:
  case Op::Put:
    return true;
  default:
    return false;
  }
}

// The candidate is binding 0 relative to its let body. Track a direct mut loan
// as a second name for the same buffer. Reject every other use, including a
// view, call, transfer or explicit drop. Count both arms as an upper bound;
// an outer owner is read-only inside a loop, so its contents are invariant.
inline bool localByteUses(const Expr &expr, int64_t depth, std::optional<int64_t> loan,
                          bool repeated, int64_t &pushesLeft, size_t &visitsLeft,
                          std::vector<const Expr *> &uses) {
  if (visitsLeft == 0)
    return false;
  --visitsLeft;
  auto namesBuffer = [&](const Expr &e) {
    if (e.op != Op::Local)
      return false;
    int64_t slot = depth - 1 - e.number;
    return slot == 0 || slot == loan;
  };
  if (namesBuffer(expr))
    return false;
  bool receiver = !expr.inputs.empty() && namesBuffer(expr.inputs.front());
  if (receiver && expr.op != Op::Mut && !localByteOperation(expr.op))
    return false;
  if (receiver && repeated &&
      (expr.op == Op::Push || expr.op == Op::Put || expr.op == Op::Clear))
    return false;
  if (receiver && expr.op == Op::Push && --pushesLeft < 0)
    return false;

  if (receiver && localByteOperation(expr.op))
    uses.push_back(&expr);

  for (size_t i = receiver ? 1 : 0; i < expr.inputs.size(); ++i) {
    int64_t bindings = 0;
    bool loopBody = i == 2 && (expr.op == Op::Fold || expr.op == Op::Each);
    if (i == 1 && (expr.op == Op::Let || expr.op == Op::Mut || expr.op == Op::TryAllocate))
      bindings = 1;
    if (loopBody)
      bindings = expr.op == Op::Each ? 3 : 2;
    if (!localByteUses(expr.inputs[i], depth + bindings,
                       receiver && expr.op == Op::Mut ? std::optional{depth} : loan,
                       repeated || loopBody, pushesLeft, visitsLeft, uses))
      return false;
  }
  return true;
}

// IDs are occurrences in one checked tree. The plan never uses runtime ticket
// equality. It is shared by lowering and the source-side translation model.
struct LocalBytePlan {
  std::map<const Expr *, int64_t> capacities;
  std::map<const Expr *, const Expr *> owners;
};

inline LocalBytePlan planLocalBytes(const Function &fn, const Cleanup &cleanup) {
  LocalBytePlan plan;
  if (!fn.sig.effects.memory || fn.taskGroup || !fn.sig.capabilities.empty())
    return plan;
  int64_t storage = MaxLocalByteStorage;
  size_t visits = MaxLocalByteVisits;
  eachExpression(fn.body, [&](const Expr &binding) {
    if (binding.op != Op::Let || !cleanup.locals.contains(&binding))
      return;
    const auto &allocation = binding.inputs[0];
    if (allocation.op != Op::Allocate || allocation.type.kind() != Type::Kind::Bytes ||
        allocation.inputs[0].op != Op::Integer)
      return;
    auto size = allocation.inputs[0].number;
    if (size <= 0 || size > MaxLocalByteCapacity || size + 8 > storage)
      return;
    auto pushesLeft = size;
    std::vector<const Expr *> uses;
    if (!localByteUses(binding.inputs[1], 1, std::nullopt, false, pushesLeft, visits, uses) ||
        pushesLeft == size)
      return;
    plan.capacities.emplace(&binding, size);
    for (auto *use : uses)
      plan.owners.emplace(use, &binding);
    storage -= size + 8;
  });
  return plan;
}
} // namespace graphc::detail
