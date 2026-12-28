#include "Symbolic.h"
#include "graphc/Semantics/Storage.h"
#include <algorithm>

namespace graphc::detail::symbolic {
namespace {
// The dense entries of any table are the prefix of some ordering of its
// key domain. For a lookup we observe the rank of one key. For iteration we
// observe the inverse at one dense index. Require the two to agree at every
// observed key and index. These partial bijections can always be completed.
// A key is present exactly when its rank is less than the table length.
//
// Small key types need their exact cardinality, including the absent keys.
// For larger domains use enough ranks for every possible entry, plus every
// distinct lookup in the bounded formula. No rank escapes the translation.
constexpr uint64_t MaxRanks = uint64_t{1} << 31;
static_assert(MaxRanks > MaxMemoryBytes + 4 * FormulaSlots);

uint64_t cardinality(const Type &type) {
  switch (type.kind()) {
  case Kind::Boolean:
    return 2;
  case Kind::Integer:
    return uint64_t{1} << std::min<unsigned>(31, type.bits());
  case Kind::Float:
    return MaxRanks;
  case Kind::Enum:
    return type.length();
  case Kind::Result:
    return std::min(MaxRanks, cardinality(type.part(0)) + cardinality(type.part(1)));
  case Kind::Array:
  case Kind::Record: {
    uint64_t count = 1;
    for (size_t i = 0; i < type.length() && count < MaxRanks; ++i)
      count = std::min(MaxRanks, count * cardinality(type.part(i)));
    return count;
  }
  case Kind::String:
  case Kind::Vector: {
    uint64_t alphabet =
        type.kind() == Kind::String ? 0x110000 - 0x800 : cardinality(type.part(0));
    uint64_t count = 1; // empty sequence
    for (size_t i = 0; i < type.length() && count < MaxRanks; ++i)
      count = std::min(MaxRanks, 1 + count * alphabet);
    return count;
  }
  default:
    throw Error("unsupported", "expected an inline table key");
  }
}
} // namespace

uint64_t SymbolicCollection::capacityBound(bool imported) const {
  // A loan can name an existing compact owner. Canonical entry imports
  // still reserve four bytes per scalar.
  auto stride = type.kind() == Kind::Text && !imported ? 1 : gc_cost(type.storageFormat());
  auto n = (MaxMemoryBytes - GC_DESCRIPTOR_BYTES) / stride;
  return positions ? std::min(n, cardinality(type.part(0))) : n;
}

Term SymbolicCollection::keyAt(const Term &index) const {
  auto entry = slots::pack(at(index));
  return type.kind() == Kind::Set ? entry : slots::slice(entry, 0, type.part(0).width());
}

Term SymbolicCollection::inverse(const Term &index) const {
  return z3::select(*positions, keyAt(index)) == index;
}

Term SymbolicCollection::position(const Term &key, const Term &active,
                                  Term &constraints) const {
  auto index = z3::select(*positions, key);
  auto bound = key.ctx().bv_val(cardinality(type.part(0)), 64);
  constraints =
      constraints && z3::implies(active, z3::ult(index, bound) && keyAt(index) == key);
  return index;
}

Term Translation::lookup(const Expr &expr, const Terms &args, const Term *result, Term &live,
                         bool record) {
  auto child = [&](size_t i) { return eval(expr.inputs.at(i), args, result, live, record); };
  auto table = child(0);
  auto key = slots::pack(child(1));
  std::optional<Term> fallback;
  if (expr.op == Op::GetOr)
    fallback = child(2); // strict even when the key is present
  const auto &type = expr.inputs.front().type.storage();
  if (arena) {
    auto &block = arena->resolve(table);
    auto index = block.find(key, budget);
    auto found = z3::ult(index, block.values.length);
    if (expr.op == Op::Contains)
      return found;
    auto value = slots::part(block.tableRow(index, budget), type.element(), 1);
    if (fallback)
      return z3::ite(found, value, *fallback);
    require(live, found, "missing_key", record, expr);
    return value;
  }
  // Outside a live path a guarded operand may produce an invalid bit
  // pattern. Never require an impossible key in the table's domain.
  key = z3::ite(slots::valid(key, type.part(0)), key, z.bv_val(0, key.get_sort().bv_size()));
  auto tag = slots::slice(table, 0, 1);
  std::optional<Term> selected, value;
  for (const auto &[id, collection] : frame.collections) {
    if (collection.type != type || !collection.positions)
      continue;
    auto item = type.element();
    auto cost = item.width() * 2;
    if (cost > budget)
      throw Error("unsupported", "expanded table lookups exceed the solver limit");
    budget -= cost;
    auto matches = tag == z.bv_val(static_cast<uint64_t>(id + 1), 64);
    auto index = collection.position(key, live && matches, assumptions);
    selected = selected ? z3::ite(matches, index, *selected) : index;
    if (expr.op != Op::Contains) {
      auto entry = slots::part(collection.at(index), item, 1);
      value = value ? z3::ite(matches, entry, *value) : entry;
    }
  }
  if (!selected)
    throw Error("unsupported", "table has no immutable symbolic source");
  auto found = z3::ult(*selected, slots::slice(table, 2, 1));
  if (expr.op == Op::Contains)
    return found;
  if (fallback)
    return z3::ite(found, *value, *fallback);
  require(live, found, "missing_key", record, expr);
  return *value;
}
} // namespace graphc::detail::symbolic
