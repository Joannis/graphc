#include "Symbolic.h"
#include "graphc/Semantics/Storage.h"

namespace graphc::detail::symbolic {
// Storage identities are static in this fragment. Source zero is the
// immutable input. Choices of owner, calls and escaping loans are excluded.
SymbolicArena::Block *SymbolicArena::source(const Term &tag) {
  uint64_t id;
  if (!tag.simplify().is_numeral_u64(id))
    throw Error("unsupported", "conditional owner in a local allocation proof");
  if (!id)
    return nullptr;
  auto it = blocks.find(id);
  if (it == blocks.end())
    throw Error("unsupported", "unknown allocation in a local allocation proof");
  return &it->second;
}

SymbolicArena::Block &SymbolicArena::resolve(const Term &view) {
  auto *block = source(slots::slice(view, 0, 1));
  if (!block)
    throw Error("unsupported", "the immutable input has no local allocation");
  return *block;
}

void SymbolicArena::charge(const Term &live, const Term &bytes) {
  used = z3::ite(live, used + bytes, used);
  peak = z3::ite(z3::ugt(used, peak), used, peak);
}

void SymbolicArena::release(Block &block, const Term &live) {
  auto &z = limit.ctx();
  auto cost = z.bv_val(gc_cost(block.values.type.storageFormat()), 64);
  auto size = z.bv_val(GC_DESCRIPTOR_BYTES, 64) + block.capacity * cost;
  used = z3::ite(live && block.alive, used - size, used);
  block.alive = block.alive && !live;
}

// Mirror gc_grow. All capacities on reachable paths are at most the arena
// limit. Compare before multiplying so signed negatives and huge requests
// fail without wrapping an intermediate byte count.
Term SymbolicArena::grow(Block &block, const Term &live, const Term &minimum, bool exact) {
  auto &z = limit.ctx();
  auto cost = z.bv_val(gc_cost(block.values.type.storageFormat()), 64);
  auto extra = z3::udiv(limit - used, cost);
  auto &capacity = block.capacity;
  auto fits = z3::ule(minimum, capacity + extra);
  auto active = live && fits && z3::ugt(minimum, capacity);
  auto target = minimum;
  if (!exact) {
    auto growth = z3::ite(z3::ule(capacity, extra), capacity, z3::lshr(extra + 1, 1));
    target = z3::ite(z3::ult(minimum, capacity + growth), capacity + growth, minimum);
  }
  charge(active, (target - capacity) * cost);
  capacity = z3::ite(active, target, capacity);
  return fits;
}

Term Translation::allocationScope(const Expr &expr, const Terms &args, const Term *result,
                                  Term &live, bool record) {
  const auto &allocation = expr.inputs.at(0);
  if (allocation.op != Op::Allocate)
    throw Error("unsupported", "local allocation proofs require direct alloc bindings");
  auto capacity = eval(allocation.inputs.at(0), args, result, live, record);
  auto free = arena->limit - arena->used;
  auto header = z.bv_val(GC_DESCRIPTOR_BYTES, 64);
  auto cost = z.bv_val(gc_cost(allocation.type.storageFormat()), 64);
  auto fits = z3::uge(free, header) && z3::ule(capacity, z3::udiv(free - header, cost));
  bool attempt = expr.op == Op::TryAllocate;
  if (!attempt)
    require(live, fits, "allocation", record, allocation);
  auto yesPath = attempt ? live && fits : live;
  auto id = arena->next++;
  auto &block =
      arena->blocks
          .emplace(id, SymbolicArena::Block{SymbolicCollection(z, allocation.type, id),
                                            capacity, yesPath})
          .first->second;
  block.values.length = z.bv_val(0, 64);
  arena->charge(yesPath, header + capacity * cost);
  locals.push_back(z3::concat(z.bv_val(static_cast<uint64_t>(id), 64), z.bv_val(0, 128)));
  auto yes = eval(expr.inputs.at(1), args, result, yesPath, record);
  locals.pop_back();
  arena->release(block, yesPath);
  arena->blocks.erase(id);
  if (!attempt) {
    live = yesPath;
    return yes;
  }
  auto noPath = live && !fits;
  auto no = eval(expr.inputs.at(2), args, result, noPath, record);
  live = yesPath || noPath;
  return z3::ite(fits, yes, no);
}

// Overlay the copied portion of the source array followed by each of its
// writes in order. Clip those writes to the copied range before rebasing.
// The bias is a modular difference, used only inside the guarded interval.
void SymbolicCollection::extend(const Term &active, const Term &offset, const Term &count,
                                const Term &source, std::span<const SymbolicSpan> updates,
                                size_t &budget) {
  auto cost = (updates.size() + 1) * type.element().width();
  if (cost > budget || writes.size() + updates.size() >= MaxExpressionOperations)
    throw Error("unsupported", "expanded bulk copies exceed the formula budget");
  budget -= cost;
  auto end = z3::ite(active, length + count, length);
  auto bias = offset - length;
  writes.push_back({length, end, source, bias});
  for (const auto &update : updates) {
    auto lo = z3::ite(z3::ult(offset, update.begin), update.begin, offset);
    auto hi = z3::ite(z3::ult(offset + count, update.end), offset + count, update.end);
    auto start = lo - bias;
    auto stop = z3::ite(active && z3::ult(lo, hi), hi - bias, start);
    writes.push_back({start, stop, update.source, bias + update.bias});
  }
  length = end;
}

Term Translation::mutate(const Expr &expr, const Terms &args, const Term *result, Term &live,
                         bool record) {
  switch (expr.op) {
  case Op::MemoryLimit:
    return arena->limit;
  case Op::MemoryUsed:
    return arena->used;
  case Op::MemoryPeak:
    return arena->peak;
  case Op::Drop:
  case Op::Clear:
  case Op::Push:
  case Op::TryPush:
  case Op::Put:
  case Op::Reserve:
  case Op::TryReserve:
  case Op::Extend:
  case Op::TryExtend:
    break;
  default:
    throw Error("unsupported", "operation outside the local allocation proof model");
  }
  auto child = [&](size_t i) { return eval(expr.inputs.at(i), args, result, live, record); };
  auto &block = arena->resolve(child(0));
  auto &seq = block.values;
  auto zero = z.bv_val(0, 64);
  if (expr.op == Op::Drop) {
    arena->release(block, live);
    return zero;
  }
  if (expr.op == Op::Clear) {
    seq.length = z3::ite(live, zero, seq.length);
    return zero;
  }
  if (expr.op == Op::Reserve || expr.op == Op::TryReserve) {
    auto minimum = child(1);
    auto fits = arena->grow(block, live, minimum, true);
    if (expr.op == Op::TryReserve)
      return fits;
    require(live, fits, "allocation", record, expr);
    return block.capacity;
  }
  if (expr.op == Op::Extend || expr.op == Op::TryExtend) {
    auto from = child(1);
    auto *source = arena->source(slots::slice(from, 0, 1));
    auto offset = slots::slice(from, 1, 1);
    auto count = slots::slice(from, 2, 1);
    if (source == &block || (!source && !input))
      throw Error("unsupported", "bulk copy needs a distinct source");
    auto fits = arena->grow(block, live, seq.length + count, false);
    if (expr.op == Op::Extend)
      require(live, fits, "allocation", record, expr);
    if (source)
      seq.extend(live && fits, offset, count, source->values.data, source->values.writes,
                 budget);
    else
      seq.extend(live && fits, offset, count, input->bytes, {}, budget);
    return expr.op == Op::TryExtend ? fits : seq.length;
  }

  // Strict operands can themselves mutate the receiver. Read its current
  // count only after evaluating both the index and the value.
  bool push = expr.op != Op::Put;
  auto index = push ? zero : child(1);
  auto value = child(push ? 1 : 2);
  if (push)
    index = seq.length;
  else
    require(live, z3::ult(index, seq.length), "bounds", record, expr);

  auto packed = slots::pack(value);
  if (seq.type.kind() == Kind::Bytes) {
    require(live, z3::ule(value, z.bv_val(255, 64)), "byte_range", record, expr);
    packed = value.extract(7, 0);
  } else if (seq.type.kind() == Kind::Text) {
    require(live, slots::unicode(value), "unicode", record, expr);
    packed = value.extract(20, 0);
  }
  auto fits = push ? arena->grow(block, live, seq.length + 1, false) : z.bool_val(true);
  if (expr.op == Op::Push)
    require(live, fits, "allocation", record, expr);
  auto write = live && fits;
  if (seq.writes.empty())
    seq.data = z3::ite(write, z3::store(seq.data, index, packed), seq.data);
  else {
    if (seq.writes.size() >= MaxExpressionOperations)
      throw Error("unsupported", "expanded collection writes exceed 4096 spans");
    seq.writes.push_back({index, z3::ite(write, index + 1, index), packed, zero});
  }
  if (push)
    seq.length = z3::ite(write, seq.length + 1, seq.length);
  return expr.op == Op::TryPush ? fits : seq.length;
}
} // namespace graphc::detail::symbolic
