#include "../Semantics/Sites.h"
#include "Symbolic.h"
#include "graphc/Semantics/Storage.h"

namespace graphc::detail {
bool needsFreshArena(const Function &fn, const Specification &spec) {
  if (!fn.sig.effects.memory)
    return false;
  bool needed = spec.sharedArena || fn.sig.result.owner();
  auto visit = [&](const Expr &expr) {
    needed |= expr.op == Op::Allocate || expr.op == Op::TextLiteral ||
              expr.op == Op::BytesLiteral || expr.op == Op::MemoryLimit ||
              expr.op == Op::MemoryUsed || expr.op == Op::MemoryPeak || expr.op == Op::Mut ||
              expr.op == Op::Drop || expr.op == Op::Move ||
              (expr.op >= Op::Push && expr.op <= Op::Remove) || expr.op == Op::Sort ||
              expr.op == Op::SortBy || expr.op == Op::Clear ||
              (expr.op == Op::Put && expr.memoryOperation());
  };
  eachExpression(fn.body, visit);
  eachExpression(spec.pre, visit);
  eachExpression(spec.post, visit);
  return needed;
}

void requireModeledMemory(const Function &fn, bool fresh, bool shared, bool inlined) {
  if (!fn.sig.effects.memory)
    return;
  auto reject = [&](std::string reason) {
    throw Error("unsupported", std::move(reason), fn.id.str());
  };
  auto storage = [&](const Type &type) {
    if (type.nested())
      reject("nested storage is outside the collection proof model");
    if (fresh && type.collection() && type.storage().kind() != Type::Kind::Bytes &&
        type.storage().kind() != Type::Kind::DynamicVector &&
        type.storage().kind() != Type::Kind::Text)
      reject("fresh arena inputs and returns must be flat sequences");
  };
  for (const auto &type : fn.sig.parameters)
    storage(type);
  storage(fn.sig.result);
  if (!fresh && fn.sig.result.collection())
    reject("a returned allocation requires a fresh arena");
  if (fresh && !shared && !fn.callees.empty())
    reject("a local allocation proof needs explicit call expansion");
  // A read-only summary keyed by a descriptor could otherwise be reused
  // after writes to the very same block.
  if (shared && !inlined)
    for (auto &[id, sig] : fn.callees)
      if (sig.hasCollections())
        reject("a shared arena proof cannot pass storage to a summary");
  eachExpression(fn.body, [&](const Expr &expr) {
    if (expr.type.nested())
      reject("nested storage is outside the collection proof model");
    if ((expr.op == Op::Fold || expr.op == Op::Each) && expr.type.indirect())
      storage(expr.type);
    if (!inlined && expr.op == Op::Call && expr.type.collection())
      reject("a collection-returning call has no read-only summary");
    if (!expr.memoryOperation())
      return;
    switch (expr.op) {
    case Op::Range:
    case Op::InputView:
    case Op::Length:
    case Op::At:
    case Op::Borrow:
    case Op::Slice:
    case Op::Contains:
    case Op::Get:
    case Op::GetOr:
    case Op::Each:
      return;
    case Op::Move:
    case Op::Insert:
    case Op::TryInsert:
    case Op::Remove:
    case Op::Sort:
    case Op::SortBy:
    case Op::TextLiteral:
    case Op::BytesLiteral:
    case Op::Allocate:
    case Op::TryAllocate:
    case Op::Mut:
    case Op::Push:
    case Op::TryPush:
    case Op::Extend:
    case Op::TryExtend:
    case Op::Put:
    case Op::Reserve:
    case Op::TryReserve:
    case Op::Clear:
    case Op::Drop:
    case Op::MemoryLimit:
    case Op::MemoryUsed:
    case Op::MemoryPeak:
      if (fresh)
        return;
      break;
    case Op::EmitBytes:
      if (expr.inputs.at(0).type.storage().kind() == Type::Kind::Bytes)
        return;
      break;
    case Op::Capacity:
      if (fresh || expr.inputs.at(0).type.kind() == Type::Kind::View)
        return;
      break;
    default:
      break;
    }
    reject(std::string(name(expr.op)) + " is outside this collection proof model");
  });
}

namespace symbolic {
namespace {
unsigned elementBits(const Type &type) {
  if (type.kind() == Kind::Bytes)
    return 8;
  if (type.kind() == Kind::Text)
    return 21;
  return static_cast<unsigned>(type.element().width() * 64);
}
} // namespace

SymbolicCollection::SymbolicCollection(z3::context &z, const Type &source, size_t index)
    : type(source.storage()), length(slots::boundedWord<MaxMemoryBytes>(
                                  z, ("view_length_" + std::to_string(index)).c_str())),
      data(z.constant(("view_data_" + std::to_string(index)).c_str(),
                      z.array_sort(z.bv_sort(64), z.bv_sort(elementBits(type))))) {
  if (type.kind() == Kind::Map || type.kind() == Kind::Set)
    positions = z.constant(("view_rank_" + std::to_string(index)).c_str(),
                           z.array_sort(z.bv_sort(64 * type.part(0).width()), z.bv_sort(64)));
}

// Total, surjective projection onto valid elements. Each invalid word maps
// to the canonical zero of its type. Thus all reachable indices are valid
// without quantifiers or constraints on unobserved array cells.
Term SymbolicCollection::at(const Term &index) const {
  auto raw = SymbolicSpan::read(data, index, writes);
  auto &z = raw.ctx();
  if (type.kind() == Kind::Bytes)
    return z3::zext(raw, 56);
  if (type.kind() == Kind::Text) {
    auto point = z3::zext(raw, 43);
    return z3::ite(slots::unicode(point), point, z.bv_val(0, 64));
  }
  auto item = type.element();
  if (item == Type::Bool)
    return raw == z.bv_val(1, 64);
  if (item == Type::I64 || item == Type::U64)
    return raw;
  return z3::ite(slots::valid(raw, item), raw, z.bv_val(0, elementBits(type)));
}

Value SymbolicCollection::concrete(const z3::model &model, size_t &remaining) const {
  auto count = model.eval(length, true).get_numeral_uint64();
  auto item = type.element();
  if (count > remaining / item.width())
    return Object{{"length", count}, {"omitted", true}};
  remaining -= count * item.width();
  Array items;
  std::string bytes;
  bool packed = type.kind() == Kind::Bytes || type.kind() == Kind::Text;
  for (unsigned i = 0; i < count; ++i) {
    auto index = length.ctx().bv_val(i, 64);
    // A noncanonical or abstract model need only describe observed rows.
    // Publish a full table only when every position has a consistent key.
    if (positions && !model.eval(inverse(index), true).is_true())
      return Object{{"length", count}, {"omitted", true}};
    auto word = at(index);
    if (packed) {
      auto value = model.eval(word, true).get_numeral_uint64();
      for (size_t j = gc_stride(type.storageFormat()); j; --j)
        bytes.push_back(static_cast<char>(value >> (8 * (j - 1))));
    } else
      items.push_back(slots::concrete(model, word, item));
  }
  return packed ? type.decodeCollection(bytes) : Value(std::move(items));
}

// Source 0 denotes the immutable input. Positive source indices denote
// argument arrays in the root proof. Passing a slice to a callee preserves
// the same array and rebases only the starting element and count.
Term Translation::byteArray(const Term &origin) {
  std::optional<Term> chosen;
  if (input)
    chosen = input->bytes;
  for (const auto &[id, collection] : frame.collections) {
    if (collection.type.kind() != Kind::Bytes)
      continue;
    if (!budget)
      throw Error("unsupported", "expanded collection reads exceed the solver limit");
    --budget;
    chosen = chosen ? z3::ite(origin == z.bv_val(static_cast<uint64_t>(id + 1), 64),
                              collection.data, *chosen)
                    : collection.data;
  }
  if (!chosen)
    throw Error("unsupported", "byte view has no immutable symbolic source");
  return *chosen;
}

Term Translation::element(const Type &source, const Term &view, const Term &index) {
  if (source.kind() == Kind::Range)
    return slots::slice(view, 0, 1) + index;
  auto origin = slots::slice(view, 0, 1);
  auto offset = slots::slice(view, 1, 1) + index;
  const auto &type = source.storage();
  std::optional<Term> chosen;
  if (arena)
    if (auto *block = arena->source(origin)) {
      if (block->values.positions) {
        auto row = block->tableRow(offset, budget);
        return type.element() == Type::Bool ? row == z.bv_val(1, 64) : row;
      }
      auto cost = block->values.writes.size() * type.element().width();
      if (cost > budget)
        throw Error("unsupported", "expanded collection reads exceed the solver limit");
      budget -= cost;
      return block->values.at(offset);
    }
  if (type.kind() == Kind::Bytes)
    return z3::zext(z3::select(byteArray(origin), offset), 56);
  for (const auto &[id, collection] : frame.collections) {
    if (collection.type != type)
      continue;
    auto cost = type.element().width();
    if (budget < cost)
      throw Error("unsupported", "expanded collection reads exceed the solver limit");
    budget -= cost;
    if (collection.positions)
      assumptions = assumptions && z3::implies(z3::ult(offset, collection.length),
                                               collection.inverse(offset));
    auto item = collection.at(offset);
    chosen =
        chosen ? z3::ite(origin == z.bv_val(static_cast<uint64_t>(id + 1), 64), item, *chosen)
               : item;
  }
  if (!chosen)
    throw Error("unsupported", "collection has no immutable symbolic source");
  return *chosen;
}

Term Translation::collection(const Expr &expr, const Terms &args, const Term *result,
                             Term &live, bool record) {
  auto child = [&](size_t i) { return eval(expr.inputs.at(i), args, result, live, record); };
  if (expr.op == Op::InputView && input)
    return z3::concat(z.bv_val(0, 128), input->length);
  if (expr.op == Op::Range) {
    auto lo = child(0);
    auto hi = child(1);
    require(live, lo >= z.bv_val(0, 64) && hi >= lo, "bounds", record, expr);
    return z3::concat(lo, hi - lo);
  }
  if (expr.op == Op::Borrow || expr.op == Op::Move)
    return child(0);
  if (expr.op == Op::Get || expr.op == Op::GetOr || expr.op == Op::Contains)
    return lookup(expr, args, result, live, record);
  if (arena && expr.op == Op::Mut) {
    auto value = child(0);
    locals.push_back(value);
    auto body = child(1);
    locals.pop_back();
    return body;
  }
  if (expr.op != Op::Length && expr.op != Op::At && expr.op != Op::Slice &&
      expr.op != Op::Capacity && expr.op != Op::EmitBytes) {
    if (arena)
      return mutate(expr, args, result, live, record);
    throw Error("unsupported", "operation outside the read-only collection proof model");
  }
  auto value = child(0);
  const auto &source = expr.inputs[0].type;
  bool range = source.kind() == Kind::Range;
  auto size = slots::slice(value, range ? 1 : 2, 1);
  if (expr.op == Op::Capacity && arena && source.kind() != Kind::View) {
    // The pre-state arguments were imported at their exact length.
    if (auto *block = arena->source(slots::slice(value, 0, 1)))
      return block->capacity;
  }
  if (expr.op == Op::Length || expr.op == Op::Capacity)
    return size;
  if (expr.op == Op::EmitBytes) {
    if (source.storage().kind() != Kind::Bytes)
      throw Error("unsupported", "symbolic UTF-8 encoding is not modeled");
    auto tag = slots::slice(value, 0, 1);
    auto offset = slots::slice(value, 1, 1);
    if (auto *block = arena ? arena->source(tag) : nullptr)
      append(live, size, block->values.data, expr, offset, block->values.writes);
    else
      append(live, size, byteArray(tag), expr, offset);
    return size;
  }
  auto start = child(1);
  if (expr.op == Op::At) {
    require(live, z3::ult(start, size), "bounds", record, expr);
    return element(source, value, start);
  }
  auto count = child(2);
  require(live, z3::ule(start, size) && z3::ule(count, size - start), "bounds", record, expr);
  auto base = slots::slice(value, range ? 0 : 1, 1) + start;
  auto slice = z3::concat(base, count);
  return range ? slice : z3::concat(slots::slice(value, 0, 1), slice);
}
} // namespace symbolic
} // namespace graphc::detail
