#include "RuntimeReference.h"
#include "Symbolic.h"
#include "graphc/Semantics/Storage.h"
#include "llvm/Support/Endian.h"

namespace graphc::detail::symbolic {
// Source zero is the immutable input, 1..MaxParameters are immutable
// argument snapshots. Higher tags identify execution blocks including
// the merged snapshots of owners transferred through a conditional.
SymbolicArena::Block *SymbolicArena::source(const Term &tag) {
  uint64_t id;
  if (!tag.simplify().is_numeral_u64(id))
    throw Error("unsupported", "conditional owner in a local allocation proof");
  if (id <= MaxParameters)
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
  auto bytes = block.values.type.kind() == Kind::Text
                   ? z3::ite(block.stride == z.bv_val(1, 64), block.capacity,
                             z3::shl(block.capacity, 2))
                   : block.capacity * block.stride;
  auto size = z.bv_val(GC_DESCRIPTOR_BYTES, 64) + bytes;
  used = z3::ite(live && block.alive, used - size, used);
  block.alive = block.alive && !live;
}

// Mirror gc_grow. All capacities on reachable paths are at most the arena
// limit. Compare before multiplying so signed negatives and huge requests
// fail without wrapping an intermediate byte count.
Term SymbolicArena::grow(Block &block, const Term &live, const Term &minimum, bool exact) {
  auto &z = limit.ctx();
  if (block.values.type.kind() == Kind::Text)
    return growText(block, live, minimum, exact, z.bool_val(false));
  auto stride = gc_cost(block.values.type.storageFormat());
  auto cost = z.bv_val(stride, 64);
  auto &capacity = block.capacity;
  auto free = limit - used;
  // Bound first. A division-free threshold makes non-power-of-two hash
  // table strides as cheap to check as plain words.
  auto fits = z3::ule(minimum, capacity) ||
              (z3::ule(minimum, z.bv_val(MaxMemoryBytes / stride, 64)) &&
               z3::ule((minimum - capacity) * cost, free));
  auto active = live && fits && z3::ugt(minimum, capacity);
  auto target = minimum;
  if (!exact) {
    // For capacities 0 and 1 the minimum always wins on a growth.
    uint64_t current;
    if (!capacity.simplify().is_numeral_u64(current) || current > 1) {
      constexpr auto bits = std::bit_width(MaxMemoryBytes);
      auto extra =
          z3::zext(z3::udiv(free.extract(bits - 1, 0), z.bv_val(stride, bits)), 64 - bits);
      auto growth = z3::ite(z3::ule(capacity, extra), capacity, z3::lshr(extra + 1, 1));
      target = z3::ite(z3::ult(minimum, capacity + growth), capacity + growth, minimum);
    }
  }
  charge(active, (target - capacity) * cost);
  capacity = z3::ite(active, target, capacity);
  return fits;
}

Term SymbolicArena::growText(Block &block, const Term &live, const Term &minimum, bool exact,
                             const Term &promote) {
  auto &z = limit.ctx();
  auto one = z.bv_val(1, 64);
  auto wide = z.bv_val(4, 64);
  auto capacity = block.capacity;
  // Changing width within an existing reservation needs exactly three
  // extra bytes per scalar. Keep this common case division-free and avoid
  // modeling a capacity change when the requested size is already equal.
  if (z3::eq(minimum.simplify(), capacity.simplify())) {
    auto widening = (block.stride == one && promote).simplify();
    auto extra = capacity * z.bv_val(3, 64);
    auto fits = !widening || z3::ule(extra, limit - used);
    auto active = live && widening && fits;
    charge(active, extra);
    block.stride = z3::ite(active, wide, block.stride);
    return fits;
  }
  auto stride = z3::ite(promote, wide, block.stride);
  auto oldBytes = z3::ite(block.stride == one, capacity, z3::shl(capacity, 2));
  auto available = limit - used + oldBytes;
  auto maximum = z3::ite(stride == one, available, z3::lshr(available, 2));
  auto fits = z3::ule(capacity, maximum) && z3::ule(minimum, maximum);
  auto target = minimum;
  if (!exact) {
    auto extra = maximum - capacity;
    auto growth = z3::ite(z3::ule(capacity, extra), capacity, z3::lshr(extra + 1, 1));
    target = z3::ite(z3::ult(minimum, capacity + growth), capacity + growth, minimum);
  }
  target = z3::ite(z3::ugt(minimum, capacity), target, capacity);
  auto active = live && fits;
  charge(active, z3::ite(stride == one, target, z3::shl(target, 2)) - oldBytes);
  block.capacity = z3::ite(active, target, capacity);
  block.stride = z3::ite(active, stride, block.stride);
  return fits;
}

// The contract arguments retain the pre-state. The execution uses a
// distinct arena tag for each imported sequence. Typed loans in the body
// alias that block and copies snapshot the writes at the time of copying.
Term Translation::execute(const Function &fn, Term &live) {
  if (!arena)
    return eval(fn.body, frame.args, nullptr, live);
  Terms arguments = frame.args;
  for (auto &[pos, source] : frame.collections) {
    auto stride = gc_cost(source.type.storageFormat());
    auto size = z.bv_val(GC_DESCRIPTOR_BYTES, 64) + source.length * z.bv_val(stride, 64);
    require(live, z3::ule(size, arena->limit - arena->used), "argument_import", true,
            fn.body);
    arena->charge(live, size);
    auto id = arena->next++;
    arena->blocks.emplace(id,
                          SymbolicArena::Block{source, source.length, live,
                                               z.bv_val(stride, 64), MaxProofIterations + 1});
    arguments[pos] = z3::concat(z.bv_val(static_cast<uint64_t>(id), 64),
                                z3::concat(z.bv_val(0, 64), source.length));
  }
  return invoke(fn, arguments, live);
}

Term Translation::invoke(const Function &fn, const Terms &arguments, Term &live) {
  if (runtime)
    return runtime->invoke(fn, arguments, live);
  if (!arena || !fn.sig.effects.memory)
    return eval(fn.body, arguments, nullptr, live);
  // Reuse the same lexical cleanup plan as lowering. A move into a
  // return, binding, or callee must not release its source at scope exit.
  auto plan = checkOwnership(fn);
  auto *outer = cleanup;
  cleanup = &plan;
  auto output = eval(fn.body, arguments, nullptr, live);
  for (auto pos : plan.parameters)
    arena->release(arena->resolve(arguments.at(pos)), live);
  cleanup = outer;
  if (fn.sig.result.owner()) {
    auto &block = arena->resolve(output);
    require(live, block.alive, "invalid_owner", true, fn.body);
    output = z3::concat(slots::slice(output, 0, 2), block.values.length);
  }
  return output;
}

Term Translation::load(const Expr &expr, const Term &value) {
  if (cleanup && (expr.type.owner() || expr.type.kind() == Kind::Mut)) {
    auto length = arena->resolve(value).values.length;
    return z3::concat(slots::slice(value, 0, 2), length);
  }
  return value;
}

Value Translation::concreteResult(const z3::model &model, const Term &output,
                                  const Type &type) {
  if (!type.owner())
    return slots::concrete(model, output, type);
  auto &sequence = arena->resolve(output).values;
  size_t remaining = std::min(size_t(4096), FormulaSlots / (1 + sequence.writes.size()));
  return sequence.concrete(model, remaining);
}

// Ownership checking has established that both arms transfer the same
// bindings and that no loans escape. Give the selected owner a single
// new symbolic tag, without allocating anything in the modeled arena.
// Reads of the old arrays (including previously emitted bytes) keep their
// immutable snapshots. Only spans from the chosen branch are active.
Term Translation::selectValue(const Type &type, const Term &condition, const Term &yes,
                              const Term &no) {
  if (!arena || !type.owner())
    return z3::ite(condition, yes, no);
  auto &a = arena->resolve(yes), &b = arena->resolve(no);
  if (&a == &b)
    return z3::concat(slots::slice(yes, 0, 2), a.values.length);
  if (a.values.positions || b.values.positions)
    throw Error("unsupported", "conditional transfers of hash tables are not modeled");
  auto count = a.values.writes.size() + b.values.writes.size();
  if (count > MaxExpressionOperations || budget < count)
    throw Error("unsupported", "conditional storage exceeds the formula budget");
  budget -= count;
  auto id = arena->next++;
  SymbolicCollection values(z, type, id);
  values.length = z3::ite(condition, a.values.length, b.values.length);
  values.data = z3::ite(condition, a.values.data, b.values.data);
  auto append = [&](const Term &take, const SymbolicCollection &source) {
    for (const auto &span : source.writes)
      values.writes.push_back(
          {span.begin, z3::ite(take, span.end, span.begin), span.source, span.bias});
  };
  append(condition, a.values);
  append(!condition, b.values);
  auto out =
      z3::concat(z.bv_val(uint64_t(id), 64), z3::concat(z.bv_val(0, 64), values.length));
  arena->blocks.emplace(id, SymbolicArena::Block{std::move(values),
                                                 z3::ite(condition, a.capacity, b.capacity),
                                                 z3::ite(condition, a.alive, b.alive),
                                                 z3::ite(condition, a.stride, b.stride),
                                                 std::max(a.maxLength, b.maxLength)});
  return out;
}

Term Translation::allocate(const Expr &allocation, const Terms &args, const Term *result,
                           Term &live, bool record, Term *success) {
  std::string encoded;
  size_t count = 0;
  bool text = allocation.op == Op::TextLiteral;
  auto capacity = z.bv_val(0, 64);
  if (text || allocation.op == Op::BytesLiteral) {
    // Use the canonical transfer encoding, just as for typed arguments.
    // Charge for every store and bound the solver's array expression depth.
    if (allocation.text->size() > (text ? 4 : 1) * MaxExpressionOperations)
      throw Error("unsupported", "owned literal exceeds 4096 elements");
    encoded = text ? allocation.type.encodeCollection(*allocation.text) : *allocation.text;
    count = encoded.size() / (text ? 4 : 1);
    if (count > MaxExpressionOperations || count > budget / 2)
      throw Error("unsupported", "owned literal exceeds the formula budget");
    budget -= 2 * count;
    capacity = z.bv_val(uint64_t(count), 64);
  } else if (allocation.op == Op::Allocate)
    capacity = eval(allocation.inputs.at(0), args, result, live, record);
  else
    throw Error("unsupported", "expected a flat collection allocation");
  auto free = arena->limit - arena->used;
  auto header = z.bv_val(GC_DESCRIPTOR_BYTES, 64);
  auto stride = !text && allocation.type.kind() == Kind::Text
                    ? 1
                    : gc_cost(allocation.type.storageFormat());
  auto cost = z.bv_val(stride, 64);
  auto fits =
      z3::ule(capacity, z.bv_val((MaxMemoryBytes - GC_DESCRIPTOR_BYTES) / stride, 64)) &&
      z3::ule(header + capacity * cost, free);
  if (success)
    *success = fits;
  else
    require(live, fits, "allocation", record, allocation);
  auto active = live && fits;
  auto id = arena->next++;
  auto &block =
      arena->blocks
          .emplace(id, SymbolicArena::Block{SymbolicCollection(z, allocation.type, id),
                                            capacity, active, cost})
          .first->second;
  block.values.length = z.bv_val(uint64_t(count), 64);
  block.maxLength = count;
  for (size_t i = 0; i < count; ++i) {
    uint32_t item = text ? llvm::support::endian::read32be(encoded.data() + 4 * i)
                         : static_cast<unsigned char>(encoded[i]);
    block.values.data = z3::store(block.values.data, z.bv_val(uint64_t(i), 64),
                                  z.bv_val(item, text ? 21 : 8));
  }
  arena->charge(active, header + capacity * cost);
  return z3::concat(z.bv_val(static_cast<uint64_t>(id), 64),
                    z3::concat(z.bv_val(0, 64), block.values.length));
}

Term Translation::allocationScope(const Expr &expr, const Terms &args, const Term *result,
                                  Term &live, bool record) {
  auto fits = z.bool_val(false);
  auto owner = allocate(expr.inputs.at(0), args, result, live, record, &fits);
  auto yesPath = live && fits;
  locals.push_back(owner);
  auto yes = eval(expr.inputs.at(1), args, result, yesPath, record);
  locals.pop_back();
  if (cleanup && cleanup->locals.contains(&expr))
    arena->release(arena->resolve(owner), yesPath);
  auto noPath = live && !fits;
  auto no = eval(expr.inputs.at(2), args, result, noPath, record);
  live = yesPath || noPath;
  return selectValue(expr.type, fits, yes, no);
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
  case Op::Insert:
  case Op::TryInsert:
  case Op::Remove:
  case Op::Sort:
  case Op::SortBy:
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
  // A single update can add at most one row. When every possible prefix
  // fits the reserved space, omit growth (including its bit-vector divide)
  // from the formula. Larger bounds can be saturated by a bulk copy.
  auto growOne = [&](const Term &minimum) {
    uint64_t capacity;
    if (block.maxLength <= MaxProofIterations &&
        block.capacity.simplify().is_numeral_u64(capacity) && block.maxLength < capacity)
      return z.bool_val(true);
    return arena->grow(block, live, minimum, false);
  };
  if (expr.op == Op::Drop) {
    arena->release(block, live);
    return zero;
  }
  if (expr.op == Op::Clear) {
    seq.length = z3::ite(live, zero, seq.length);
    return zero;
  }
  if (expr.op == Op::Sort || expr.op == Op::SortBy) {
    block.sort(expr, live, budget);
    return seq.length;
  }
  if (expr.op == Op::Insert || expr.op == Op::TryInsert || expr.op == Op::Remove) {
    auto key = slots::pack(child(1));
    auto row = key;
    if (expr.inputs.size() == 3)
      row = z3::concat(key, slots::pack(child(2)));
    // A strict value expression may have changed the table.
    auto index = block.find(key, budget);
    auto found = z3::ult(index, seq.length);
    if (expr.op == Op::Remove) {
      auto erase = live && found;
      auto last = seq.length - 1;
      auto replacement = block.tableRow(last, budget);
      block.writeTable(index, replacement, erase, budget);
      seq.length = z3::ite(erase, last, seq.length);
      return found;
    }
    auto size = z3::ite(found, seq.length, seq.length + 1);
    auto fits = growOne(size);
    if (expr.op == Op::Insert)
      require(live, fits, "allocation", record, expr);
    auto write = live && fits;
    if (block.maxLength >= MaxProofIterations)
      throw Error("unsupported", "local table proofs allow at most 64 insertions");
    block.writeTable(index, row, write, budget);
    // This new slot is only observable if this insertion appends at the
    // old upper bound, or a later write initializes the slot first.
    block.tableRows.push_back(row);
    seq.length = z3::ite(write, size, seq.length);
    ++block.maxLength;
    return expr.op == Op::TryInsert ? fits : !found;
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
    if (source == &block || (!source && (!input || seq.type.kind() == Kind::Text)))
      throw Error("unsupported", "bulk copy needs a distinct source");
    auto minimum = seq.length + count;
    auto fits = seq.type.kind() == Kind::Text
                    ? arena->growText(block, live, minimum, false,
                                      source->stride != z.bv_val(1, 64) && count != zero)
                    : arena->grow(block, live, minimum, false);
    if (expr.op == Op::Extend)
      require(live, fits, "allocation", record, expr);
    uint64_t upper;
    if (count.simplify().is_numeral_u64(upper))
      block.maxLength += std::min<uint64_t>(upper, MaxProofIterations + 1);
    else if (source)
      block.maxLength += std::min<size_t>(source->maxLength, MaxProofIterations + 1);
    else
      block.maxLength = MaxProofIterations + 1;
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
  bool textWrite = seq.type.kind() == Kind::Text;
  auto fits = textWrite ? arena->growText(block, live, push ? seq.length + 1 : seq.length,
                                          !push, z3::uge(value, z.bv_val(128, 64)))
              : push    ? growOne(seq.length + 1)
                        : z.bool_val(true);
  if (expr.op == Op::Push || (textWrite && !push))
    require(live, fits, "allocation", record, expr);
  auto write = live && fits;
  if (seq.writes.empty())
    seq.data = z3::ite(write, z3::store(seq.data, index, packed), seq.data);
  else {
    if (seq.writes.size() >= MaxExpressionOperations)
      throw Error("unsupported", "expanded collection writes exceed 4096 spans");
    seq.writes.push_back({index, z3::ite(write, index + 1, index), packed, zero});
  }
  if (push) {
    ++block.maxLength;
    seq.length = z3::ite(write, seq.length + 1, seq.length);
  }
  return expr.op == Op::TryPush ? fits : seq.length;
}
} // namespace graphc::detail::symbolic
