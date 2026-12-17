#include "Symbolic.h"

namespace graphc::detail::symbolic {
namespace {
void chargeRows(const SymbolicArena::Block &block, size_t &budget) {
  auto cost = (block.tableRows.size() + 1) * block.values.type.element().width();
  if (cost > budget)
    throw Error("unsupported", "expanded local table operation exceeds the formula budget");
  budget -= cost;
}
} // namespace

// Local tables start empty and only acquire entries by checked writes.
// Search their dense prefix directly. Returning the length for absence
// also gives the exact position of the next insertion.
Term SymbolicArena::Block::find(const Term &packedKey, size_t &budget) const {
  chargeRows(*this, budget);
  auto &z = packedKey.ctx();
  auto found = values.length;
  for (size_t i = 0; i < tableRows.size(); ++i) {
    auto index = z.bv_val(static_cast<uint64_t>(i), 64);
    auto key = slots::slice(tableRows[i], 0, values.type.part(0).width());
    found = z3::ite(z3::ult(index, values.length) && key == packedKey, index, found);
  }
  return found;
}

Term SymbolicArena::Block::tableRow(const Term &index, size_t &budget) const {
  chargeRows(*this, budget);
  auto &z = index.ctx();
  // The caller guards the read by membership or an explicit bounds check.
  auto row = z.bv_val(0, 64 * values.type.element().width());
  for (size_t i = 0; i < tableRows.size(); ++i)
    row = z3::ite(index == z.bv_val(static_cast<uint64_t>(i), 64), tableRows[i], row);
  return row;
}

void SymbolicArena::Block::writeTable(const Term &index, const Term &row, const Term &active,
                                      size_t &budget) {
  chargeRows(*this, budget);
  for (size_t i = 0; i < tableRows.size(); ++i) {
    auto matches = index == index.ctx().bv_val(static_cast<uint64_t>(i), 64);
    tableRows[i] = z3::ite(active && matches, row, tableRows[i]);
  }
}

namespace {
// Ascending comparison in the runtime's representation. Signed integers
// are already extended. Float comparisons use the same monotone bit keys
// as gc_order on canonical finite values, including the unique zero.
Term ordered(const Term &word, const Type &type) {
  if (!type.isSigned() && type.kind() != Kind::Float)
    return word;
  auto bits = type == Type::F32 ? word.extract(31, 0) : word;
  auto sign = bits.ctx().bv_val(uint64_t{1} << (bits.get_sort().bv_size() - 1),
                                bits.get_sort().bv_size());
  auto positive = bits ^ sign;
  if (type.isSigned())
    return positive;
  return z3::ite(bits < 0, ~bits, positive);
}

// Expand both possible child paths, gating every exchange. The actual
// length can depend on branches, fallible pushes, removals and the budget.
// Ties pick the left child and do not move an equal parent.
class Heap {
  Terms rows;
  Type key;
  size_t lane;
  Term length;

  Term word(size_t n) const { return length.ctx().bv_val(static_cast<uint64_t>(n), 64); }
  Term less(size_t i, size_t j) const {
    auto value = [&](const Term &entry) {
      if (entry.get_sort().bv_size() < 64)
        return entry; // Packed bytes and Unicode scalars are unsigned.
      return ordered(slots::slice(entry, lane, 1), key);
    };
    return z3::ult(value(rows[i]), value(rows[j]));
  }
  void exchange(size_t i, size_t j, const Term &active) {
    auto left = rows[i], right = rows[j];
    rows[i] = z3::ite(active, right, left);
    rows[j] = z3::ite(active, left, right);
  }
  void sift(size_t root, size_t end, const Term &path) {
    auto left = 2 * root + 1, right = left + 1;
    if (left >= end)
      return;
    auto active = path && z3::ult(word(left), length);
    if (right == end) {
      exchange(root, left, active && less(root, left));
      return;
    }
    auto takeRight = z3::ult(word(right), length) && less(left, right);
    auto a = active && !takeRight && less(root, left);
    auto b = active && takeRight && less(root, right);
    exchange(root, left, a);
    exchange(root, right, b);
    sift(left, end, a);
    sift(right, end, b);
  }

public:
  Heap(const Expr &expr, SymbolicArena::Block &block)
      : rows(std::move(block.tableRows)), key(block.values.type.part(0)), lane(0),
        length(block.values.length) {
    if (expr.op == Op::SortBy) {
      lane = key.offset(expr.number);
      auto field = key.part(expr.number);
      key = std::move(field);
    }
    auto &seq = block.values;
    for (size_t i = rows.size(); i < block.maxLength; ++i)
      rows.push_back(SymbolicSpan::read(seq.data, word(i), seq.writes));
  }

  void apply(SymbolicArena::Block &block, const Term &live) {
    for (size_t n = rows.size() / 2; n; --n)
      sift(n - 1, rows.size(), live);
    for (size_t n = rows.size(); n > 1; --n) {
      auto active = live && z3::ule(word(n), length);
      exchange(0, n - 1, active);
      sift(0, n - 1, active);
    }
    auto &seq = block.values;
    if (seq.positions) {
      block.tableRows = std::move(rows);
      return;
    }
    // The bound covers all reachable cells, including paths on which
    // this sort was skipped. Old copies keep their original array terms.
    for (size_t i = 0; i < rows.size(); ++i)
      seq.data = z3::store(seq.data, word(i), rows[i]);
    seq.writes.clear();
  }
};
} // namespace

void SymbolicArena::Block::sort(const Expr &expr, const Term &live, size_t &budget) {
  constexpr size_t limit = 32;
  if (maxLength > limit)
    throw Error("unsupported", "sort proofs require at most 32 statically bounded rows");
  auto cost =
      (maxLength + values.writes.size() + 1) * maxLength * values.type.element().width();
  if (cost > budget)
    throw Error("unsupported", "expanded heapsort exceeds the formula budget");
  budget -= cost;
  if (maxLength > 1)
    Heap(expr, *this).apply(*this, live);
}
} // namespace graphc::detail::symbolic
