#include "Symbolic.h"
#include "../Semantics/Invariant.h"
#include "LoopValidation.h"
#include "RuntimeReference.h"
#include "graphc/Lowering/GuardCodes.h"
#include <llvm/ADT/APFloat.h>
#include <algorithm>
#include <bit>
#include <cmath>

namespace graphc::detail::symbolic {
z3::sort valueSort(z3::context &z, const Type &type) {
  if (type.collection())
    return z.bv_sort(192);
  return type == Type::Bool ? z.bool_sort() : z.bv_sort(64 * type.width());
}

namespace {
Term variable(z3::context &z, std::string name, const Type &type) {
  return z.constant(name.c_str(), valueSort(z, type));
}

// Normalize a common checked-product test after both operands (including
// the division guard) have been evaluated. For c > 0 and x != 0 the signed
// quotient wrap(x*c)/x can equal c only when the product is representable.
// On overflow the wrapped value has either the wrong sign or magnitude
// strictly below |x|*c. The zero-divisor guard is independent of this equality.
std::optional<Term> productCheck(const Term &quotient, const Term &factor) {
  uint64_t bits;
  if (!factor.is_numeral_u64(bits) || !bits || bits > INT64_MAX || !quotient.is_app() ||
      quotient.decl().decl_kind() != Z3_OP_BSDIV)
    return {};
  auto product = quotient.arg(0), x = quotient.arg(1);
  if (!product.is_app() || product.decl().decl_kind() != Z3_OP_BMUL ||
      product.num_args() != 2 || !z3::eq(product.arg(0), x) ||
      !z3::eq(product.arg(1), factor))
    return {};
  auto &z = quotient.ctx();
  int64_t c = static_cast<int64_t>(bits);
  auto fits = x >= z.bv_val(INT64_MIN / c, 64) && x <= z.bv_val(INT64_MAX / c, 64);
  // SMT signed 0/0 is the all-ones value. A positive c cannot match.
  return x != z.bv_val(0, 64) && fits;
}

// Reject impossible unrolls before building their intermediate SMT terms.
// Count only guaranteed visits. Calls may add summaries, and storage and
// induction have their own evaluation rules. The normal charges still apply.
size_t minimumSlots(const Expr &expr, const Expr *induction) {
  size_t slots = expr.type.width();
  if (&expr == induction || expr.memoryOperation() ||
      (expr.op == Op::Let && expr.inputs.front().type.owner()))
    return slots;
  for (size_t i = 0; i < expr.inputs.size(); ++i) {
    size_t copies = expr.op == Op::Fold && i == 2 ? expr.number : 1;
    if (!copies)
      continue;
    size_t child = minimumSlots(expr.inputs[i], induction);
    if (child > (FormulaSlots - slots) / copies)
      return FormulaSlots + 1;
    slots += child * copies;
  }
  return slots;
}
} // namespace

Inputs::Inputs(const Signature &sig, bool fresh) : valid(z.bool_val(true)) {
  if (sig.effects.input) {
    input.emplace(z);
    valid = z3::ule(input->length, z.bv_val(static_cast<unsigned>(MaxInputBytes), 64));
  }
  if (fresh) {
    memoryBytes = slots::boundedWord<MaxMemoryBytes>(z, "memory_bytes");
    valid =
        valid && z3::ule(*memoryBytes, z.bv_val(static_cast<uint64_t>(MaxMemoryBytes), 64));
  }
  for (const auto &type : sig.parameters) {
    if (type.collection()) {
      auto id = args.size();
      auto &collection = collections.try_emplace(id, z, type, id).first->second;
      valid = valid && z3::ule(collection.length, z.bv_val(collection.capacityBound(fresh), 64));
      auto tag = z.bv_val(static_cast<uint64_t>(id + 1), 64);
      args.push_back(z3::concat(z3::concat(tag, z.bv_val(0, 64)), collection.length));
      continue;
    }
    args.push_back(variable(z, "arg_" + std::to_string(args.size()), type));
    if (type != Type::Bool && type != Type::I64 && type != Type::U64)
      valid = valid && slots::valid(args.back(), type);
  }
}

const char *Inputs::logic(bool floating, bool writer) const {
  if (floating)
    return input || writer || memoryBytes || !collections.empty() ? "ALL" : "QF_BVFP";
  return input || writer || memoryBytes || !collections.empty() ? "QF_AUFBV" : "QF_BV";
}

Object Inputs::witness(const z3::model &model, const Signature &sig) const {
  Array values;
  size_t remaining = 4096;
  for (size_t i = 0; i < args.size(); ++i) {
    if (auto c = collections.find(i); c != collections.end())
      values.push_back(c->second.concrete(model, remaining));
    else
      values.push_back(slots::concrete(model, args[i], sig.parameters[i]));
  }
  Object example{{"args", std::move(values)}};
  if (memoryBytes)
    example["memory_bytes"] = model.eval(*memoryBytes, true).get_numeral_uint64();
  if (input)
    input->describe(example, model);
  return example;
}

// 'live' is the set of executions that reached this expression without
// an earlier violation. Evaluate strict operands left to right.
Term Translation::eval(const Expr &expr, const Terms &args, const Term *result, Term &live,
                       bool record) {
  // Limit host stack use independently of source and execution depth.
  struct Level {
    unsigned &depth;
    ~Level() { --depth; }
  } level{nesting};
  if (++nesting > FormulaDepth)
    throw Error("unsupported", "expanded expression nesting exceeds the solver limit");
  size_t cost = expr.type.width();
  if (expr.op == Op::At || expr.op == Op::Put)
    cost += expr.inputs[0].type.width();
  if (!expr.inputs.empty() &&
      (expr.inputs.front().type.kind() == Kind::Float || expr.type.kind() == Kind::Float) &&
      (expr.op == Op::Cast || expr.op == Op::Add || expr.op == Op::Sub ||
       expr.op == Op::Mul || expr.op == Op::Div))
    cost += std::max(expr.inputs.front().type.bits(), expr.type.bits());
  if (budget < cost)
    throw Error("unsupported", "expanded formula exceeds 65536 slots");
  budget -= cost;
  if (runtime && runtime->loop && &runtime->loop->expr == &expr)
    return runtime->iterate(expr, args, live);
  if (runtime && expr.memoryOperation() && expr.op != Op::Range &&
      (expr.inputs.empty() || expr.inputs.front().type.kind() != Kind::Range))
    return runtime->eval(expr, args, live);
  if (arena && expr.op == Op::TryAllocate)
    return allocationScope(expr, args, result, live, record);
  if (arena &&
      (expr.op == Op::Allocate || expr.op == Op::TextLiteral || expr.op == Op::BytesLiteral))
    return allocate(expr, args, result, live, record, nullptr);
  if (expr.memoryOperation() && expr.op != Op::Each)
    return collection(expr, args, result, live, record);
  auto child = [&](size_t index) {
    return eval(expr.inputs.at(index), args, result, live, record);
  };
  switch (expr.op) {
  case Op::Integer:
    return z.bv_val(expr.number, 64);
  case Op::Boolean:
    return z.bool_val(expr.number != 0);
  case Op::Emit: {
    auto value = child(0);
    require(live, z3::ule(value, z.bv_val(255, 64)), "byte_range", record, expr);
    append(live, z.bv_val(1, 64), value.extract(7, 0), expr);
    return value;
  }
  case Op::EmitText: {
    auto count = z.bv_val(uint64_t(expr.text->size()), 64);
    if (!expr.text->empty()) {
      append(live, count, z.bv_val(0, 8), expr);
      emitted.segments.back().text = expr.text;
    }
    return count;
  }
  case Op::OutputLength:
    return observed->length;
  case Op::OutputByte: {
    auto index = child(0);
    require(live, z3::ult(index, observed->length), "bounds", record, expr);
    return observed == &emitted ? outputAt(index) : observed->at(index, budget);
  }
  case Op::InputLength:
  case Op::Byte: {
    if (!input)
      throw Error("unsupported", "input operation in pure formula");
    if (expr.op == Op::InputLength)
      return input->length;
    auto index = child(0);
    require(live, z3::ult(index, input->length), "bounds", record, expr);
    return z3::zext(z3::select(input->bytes, index), 56);
  }
  case Op::Argument:
    return load(expr, args.at(expr.number));
  case Op::Local:
    return load(expr, locals.at(locals.size() - 1 - expr.number));
  case Op::Constant:
  case Op::Literal:
  case Op::Record:
  case Op::Array: {
    if (expr.type.scalar())
      return child(0);
    Term words = slots::pack(child(0));
    for (size_t i = 1; i < expr.inputs.size(); ++i)
      words = z3::concat(words, slots::pack(child(i)));
    return words;
  }
  case Op::Vector:
  case Op::String: {
    auto words = z.bv_val(static_cast<unsigned>(expr.inputs.size()), 64);
    auto valid = z.bool_val(true);
    for (size_t i = 0; i < expr.inputs.size(); ++i) {
      auto item = slots::pack(child(i));
      if (expr.op == Op::String)
        valid = valid && slots::unicode(item);
      words = z3::concat(words, item);
    }
    if (expr.op == Op::String)
      require(live, valid, "unicode", record, expr);
    auto tail = 64 * expr.type.width() - words.get_sort().bv_size();
    return tail ? z3::concat(words, z.bv_val(0, tail)) : words;
  }
  case Op::At:
  case Op::Put: {
    const auto &type = expr.inputs[0].type;
    auto values = child(0);
    auto index = child(1);
    if (expr.op == Op::At && !inSummary)
      specialize(values, index);
    std::optional<Term> replacement;
    if (expr.op == Op::Put)
      replacement = child(2);
    auto length = type.sequence() ? slots::slice(values, 0, 1)
                                  : z.bv_val(static_cast<unsigned>(type.length()), 64);
    require(live, z3::ult(index, length), "bounds", record, expr);
    if (replacement && type.kind() == Kind::String)
      require(live, slots::unicode(*replacement), "unicode", record, expr);
    // An unrolled fold has a literal index. Project that element directly
    // while retaining every guard, including the dynamic length check.
    if (index.is_numeral()) {
      auto i = index.get_numeral_uint64();
      if (i >= type.length())
        i = 0; // The index guard made this path unreachable.
      return replacement ? slots::change(values, type, i, *replacement)
                         : slots::part(values, type, i);
    }
    auto read = [&] {
      auto selected = slots::part(values, type, 0);
      for (size_t i = 1; i < type.length(); ++i) {
        auto matches = index == z.bv_val(static_cast<unsigned>(i), 64);
        selected = z3::ite(matches, slots::part(values, type, i), selected);
      }
      return selected;
    };
    if (!replacement)
      return read();
    // Match symbolic terms after strict operand evaluation. Writing back
    // the identical selection preserves the complete canonical frame.
    if (expr.inputs[2].op == Op::At && z3::eq(*replacement, read()))
      return values;
    auto select = [&](unsigned i) {
      return slots::pack(
          z3::ite(index == z.bv_val(i, 64), *replacement, slots::part(values, type, i)));
    };
    auto words = select(0);
    for (size_t i = 1; i < type.length(); ++i)
      words = z3::concat(words, select(i));
    return type.sequence() ? z3::concat(length, words) : words;
  }
  case Op::Length:
  case Op::Capacity: {
    auto value = child(0);
    auto &type = expr.inputs.front().type;
    if (expr.op == Op::Length && type.sequence())
      return slots::slice(value, 0, 1);
    return z.bv_val(static_cast<unsigned>(type.length()), 64);
  }
  case Op::Append:
  case Op::Concat: {
    auto left = child(0);
    auto right = child(1);
    bool append = expr.op == Op::Append;
    auto count = append ? z.bv_val(1, 64) : slots::slice(right, 0, 1);
    auto capacity = z.bv_val(static_cast<unsigned>(expr.type.length()), 64);
    require(live, z3::ule(count, capacity - slots::slice(left, 0, 1)), "capacity", record,
            expr);
    if (append && expr.type.kind() == Kind::String)
      require(live, slots::unicode(right), "unicode", record, expr);
    auto data = append ? slots::pack(right) : slots::payload(right, expr.inputs[1].type);
    return slots::join(left, expr.type, data, count);
  }
  case Op::Slice: {
    auto value = child(0);
    auto start = child(1);
    auto count = child(2);
    auto length = slots::slice(value, 0, 1);
    require(live, z3::ule(start, length) && z3::ule(count, length - start), "bounds", record,
            expr);
    return slots::subrange(value, expr.type, start, count);
  }
  case Op::Cast:
    return cast(expr, child(0), live, record);
  case Op::With: {
    auto original = child(0);
    auto replacement = child(1);
    return slots::change(original, expr.type, expr.number, replacement);
  }
  case Op::NodeCount:
    return slots::slice(child(0), 1, 1);
  case Op::Variant: {
    std::vector<Term> values;
    for (size_t i = 0; i < expr.inputs.size(); ++i)
      values.push_back(slots::pack(child(i)));
    auto fits = z.bool_val(true);
    auto value = slots::makeVariant(expr.type, expr.number, values, fits);
    if (expr.type.recursive())
      require(live, fits, "capacity", record, expr);
    return value;
  }
  case Op::CaseIndex:
    return slots::slice(child(0), 0, 1);
  case Op::IsCase:
    return slots::slice(child(0), 0, 1) == z.bv_val(expr.number, 64);
  case Op::CaseField: {
    auto value = child(0);
    uint64_t tag = expr.number / MaxSlots;
    require(live, slots::slice(value, 0, 1) == z.bv_val(tag, 64), "variant", record, expr);
    return slots::caseField(value, expr.inputs.front().type, tag, expr.number % MaxSlots);
  }
  case Op::Ok:
  case Op::Error:
    return slots::result(expr.type, expr.op == Op::Ok, child(0));
  case Op::IsOk:
    return slots::isOk(child(0));
  case Op::Field:
  case Op::Unwrap:
  case Op::UnwrapError: {
    auto value = child(0);
    if (expr.op != Op::Field) {
      auto ok = slots::isOk(value);
      require(live, expr.number ? !ok : ok, "variant", record, expr);
    }
    return slots::part(value, expr.inputs[0].type, expr.number);
  }
  case Op::Let: {
    auto value = child(0);
    locals.push_back(value);
    if (runtime)
      runtime->enterLocal(expr);
    auto body = child(1);
    locals.pop_back();
    if (runtime)
      runtime->releaseLocal(expr, expr.inputs.front().type, value, live);
    if (cleanup && cleanup->locals.contains(&expr))
      arena->release(arena->resolve(value), live);
    return body;
  }
  case Op::Each:
  case Op::Fold: {
    if (&expr == loop)
      return induction(expr, args, live);
    auto source = child(0);
    const auto &type = expr.inputs[0].type;
    bool each = expr.op == Op::Each;
    auto count =
        each ? slots::slice(source, type.collection() ? 2 : 1, 1).simplify() : source;
    uint64_t limit = expr.number;
    if (each && !count.is_numeral_u64(limit)) {
      auto *block =
          arena && type.collection() ? arena->source(slots::slice(source, 0, 1)) : nullptr;
      if (!block)
        throw Error("unsupported", "supply an invariant for runtime-sized each");
      limit = block->maxLength;
    }
    if (limit > MaxProofIterations)
      throw Error("unsupported", "SMT loop expansion is limited to 64 iterations");
    require(live, z3::ule(count, z.bv_val(limit, 64)), "bounds", record, expr);
    auto state = child(1);
    if (limit > 1 && minimumSlots(expr.inputs.at(2), loop) > budget / limit)
      throw Error("unsupported", "expanded formula exceeds 65536 slots");
    for (uint64_t i = 0; i < limit; ++i) {
      auto index = z.bv_val(i, 64);
      auto more = z3::ult(index, count);
      auto active = live && more;
      locals.push_back(index);
      if (each)
        locals.push_back(element(type, source, index));
      locals.push_back(state);
      auto step = eval(expr.inputs.at(2), args, result, active, record);
      locals.pop_back();
      locals.pop_back();
      if (each)
        locals.pop_back();
      if (runtime)
        runtime->releaseLocal(expr, expr.type, state, active);
      if (cleanup && cleanup->locals.contains(&expr))
        arena->release(arena->resolve(state), active);
      live = (live && !more) || active;
      state = selectValue(expr.type, more, step, state);
    }
    return state;
  }
  case Op::ProofIndex:
    // Keep the caller's arbitrary word fixed through all induction phases.
    // Give each callee theorem a private substitution parameter.
    if (!arbitrary)
      arbitrary = z.bv_const("proof_index", 64);
    if (inSummary) {
      if (!parameter)
        parameter = z.bv_const("callee_index", 64);
      return *parameter;
    }
    return *arbitrary;
  case Op::Result:
    if (!result)
      throw Error("contract", "unbound result");
    return *result;
  case Op::Assert: {
    auto condition = child(0);
    require(live, condition, "assertion", record, expr);
    return child(1);
  }
  case Op::If: {
    auto condition = child(0);
    auto yesPath = live && condition;
    auto noPath = live && !condition;
    auto yes = eval(expr.inputs.at(1), args, result, yesPath, record);
    auto no = eval(expr.inputs.at(2), args, result, noPath, record);
    // Drop redundant predicates from floating-point joins. Preserve the
    // integer formula shape that the indexed proofs rely on for solver search.
    if (!floating || !z3::eq(yesPath, live && condition) ||
        !z3::eq(noPath, live && !condition))
      live = yesPath || noPath;
    return selectValue(expr.type, condition, yes, no);
  }
  case Op::Not:
    return !child(0);
  case Op::External: {
    if (!trace)
      throw Error("unsupported", "external calls require a behavior model");
    Terms actuals;
    for (size_t i = 0; i < expr.inputs.size(); ++i)
      actuals.push_back(child(i));
    if (trace->size() >= 256)
      throw Error("unsupported", "external trace exceeds 256 expanded call sites");
    auto reply = runtime
                     ? runtime->reply(expr.type, live)
                     : variable(z, "external_" + std::to_string(trace->size()), expr.type);
    if (!runtime)
      assumptions = assumptions && z3::implies(live, slots::valid(reply, expr.type));
    trace->push_back({expr.capability, live, std::move(actuals), reply});
    return reply;
  }
  case Op::Call: {
    Terms actuals;
    for (size_t i = 0; i < expr.inputs.size(); ++i)
      actuals.push_back(child(i));
    return apply(expr.target, expr, actuals, live);
  }
  default:
    break;
  }
  auto lhs = child(0);
  auto rhs = child(1);
  switch (expr.op) {
  case Op::Eq:
    if (expr.inputs.front().type == Type::I64)
      if (auto condition = productCheck(lhs, rhs))
        return *condition;
    return lhs == rhs;
  case Op::Ne:
    return lhs != rhs;
  case Op::And:
    return lhs && rhs;
  case Op::Or:
    return lhs || rhs;
  default:
    return numeric(expr, lhs, rhs, live, record);
  }
}

z3::sort Translation::floatSort(const Type &type) {
  floating = true;
  return type.bits() == 32 ? z.fpa_sort(8, 24) : z.fpa_sort(11, 53);
}
// An inclusive magnitude bound on the current path. Unknown expressions retain
// their full solver obligation. IEEE round-to-nearest is monotone, so rounding
// the sum/product of the two magnitudes bounds all sign combinations.
namespace {
struct FloatBounds {
  using Bound = std::optional<llvm::APFloat>;
  Terms facts;
  unsigned fuel = 128;

  explicit FloatBounds(const Term &live) { collect(live, 0); }

  // At a join, retain only facts which hold on every incoming path.
  unsigned remaining = 1024;
  void collect(const Term &x, unsigned depth) {
    if (!remaining || depth >= 128)
      return;
    --remaining;
    if (x.is_and()) {
      for (unsigned i = 0; i < x.num_args() && remaining; ++i)
        collect(x.arg(i), depth + 1);
    } else if (x.is_or() && x.num_args() == 2) {
      auto start = facts.size();
      collect(x.arg(0), depth + 1);
      auto mid = facts.size();
      collect(x.arg(1), depth + 1);
      auto end = facts.begin() + mid;
      auto keep = std::remove_if(facts.begin() + start, end, [&](const Term &a) {
        return std::none_of(end, facts.end(), [&](const Term &b) { return z3::eq(a, b); });
      });
      facts.erase(keep, facts.end());
    } else {
      facts.push_back(x);
    }
  }

  static bool binary64(const Term &x) {
    return x.is_fpa() && x.get_sort().fpa_ebits() == 11 && x.get_sort().fpa_sbits() == 53;
  }

  static Bound constant(const Term &x) {
    uint64_t bits;
    if (x.decl().decl_kind() != Z3_OP_FPA_TO_FP || x.num_args() != 1 ||
        !x.arg(0).is_bv() || !x.arg(0).is_numeral_u64(bits))
      return {};
    llvm::APFloat v(llvm::APFloat::IEEEdouble(), llvm::APInt(64, bits));
    return v.isFinite() ? Bound(v) : Bound{};
  }

  Bound magnitude(const Term &x) {
    if (!binary64(x) || !fuel)
      return {};
    --fuel;
    auto op = x.decl().decl_kind();
    if (auto c = constant(x)) {
      c->clearSign();
      return c;
    }
    Bound lo, hi;
    for (auto &p : facts) {
      if (p.decl().decl_kind() != Z3_OP_FPA_LE)
        continue;
      if (z3::eq(p.arg(0), x))
        hi = constant(p.arg(1));
      if (z3::eq(p.arg(1), x))
        lo = constant(p.arg(0));
    }
    if (lo && hi) {
      lo->clearSign();
      hi->clearSign();
      return *lo > *hi ? lo : hi;
    }
    if (op == Z3_OP_FPA_TO_FP && x.num_args() == 1 && x.arg(0).is_bv()) {
      auto word = x.arg(0);
      // The input domain excludes all-ones exponents.
      auto exponent = word.extract(62, 52);
      auto all = x.ctx().bv_val(2047, 11);
      for (auto &p : facts)
        if (p.is_distinct() && p.num_args() == 2 && z3::eq(p.arg(0), exponent) &&
            z3::eq(p.arg(1), all))
          return llvm::APFloat::getLargest(llvm::APFloat::IEEEdouble());
      // Recover the magnitude through floatWord's signed-zero normalization.
      if (word.is_ite() && word.arg(2).decl().decl_kind() == Z3_OP_FPA_TO_IEEE_BV &&
          z3::eq(word.arg(1), x.ctx().bv_val(0, 64)))
        return magnitude(word.arg(2).arg(0));
    }
    if (op == Z3_OP_FPA_TO_FP_UNSIGNED && x.arg(1).get_sort().bv_size() <= 32) {
      auto bits = x.arg(1);
      unsigned width = bits.get_sort().bv_size();
      uint64_t limit = (uint64_t{1} << width) - 1;
      // A nonnegative signed value bounds its unsigned low bits.
      for (auto &p : facts) {
        if (p.decl().decl_kind() != Z3_OP_SLEQ)
          continue;
        auto v = p.arg(0);
        unsigned w = v.get_sort().bv_size();
        uint64_t high;
        if (w < width || w > 64 || !p.arg(1).simplify().is_numeral_u64(high) ||
            high >= limit || !z3::eq(bits.simplify(), v.extract(width - 1, 0).simplify()))
          continue;
        for (auto &q : facts)
          if (q.decl().decl_kind() == Z3_OP_SLEQ && z3::eq(q.arg(1), v) &&
              z3::eq(q.arg(0).simplify(), x.ctx().bv_val(0, w)))
            limit = high;
      }
      return llvm::APFloat(static_cast<double>(limit));
    }
    if ((op == Z3_OP_FPA_ADD || op == Z3_OP_FPA_MUL) &&
        x.arg(0).decl().decl_kind() == Z3_OP_FPA_RM_NEAREST_TIES_TO_EVEN) {
      auto a = magnitude(x.arg(1)), b = magnitude(x.arg(2));
      if (a && b) {
        if (op == Z3_OP_FPA_ADD)
          a->add(*b, llvm::APFloat::rmNearestTiesToEven);
        else
          a->multiply(*b, llvm::APFloat::rmNearestTiesToEven);
        if (a->isFinite())
          return a;
      }
    }
    return {};
  }
};
} // namespace
Term Translation::floatWord(const Expr &expr, const Term &value, Term &live, bool record) {
  auto finite = !value.mk_is_inf() && !value.mk_is_nan();
  if (FloatBounds::binary64(value) && FloatBounds(live).magnitude(value))
    finite = z.bool_val(true);
  if (!finite.is_true())
    require(live, finite, "numeric", record, expr);
  auto word = slots::extend(value.mk_to_ieee_bv(), expr.type);
  return z3::ite(value.mk_is_zero(), z.bv_val(0, 64), word);
}
Term Translation::cast(const Expr &expr, const Term &word, Term &live, bool record) {
  const Type &from = expr.inputs.front().type, &to = expr.type;
  if (from.kind() == Kind::Integer && to.kind() == Kind::Integer)
    return slots::extend(slots::narrow(word, to), to);
  auto bits = slots::narrow(word, from);
  if (from.kind() == Kind::Integer) {
    auto sort = floatSort(to);
    auto converted =
        from.isSigned() ? z3::sbv_to_fpa(bits, sort) : z3::ubv_to_fpa(bits, sort);
    return floatWord(expr, converted, live, record);
  }
  auto value = bits.mk_from_ieee_bv(floatSort(from));
  if (to.kind() == Kind::Float)
    return floatWord(expr, z3::fpa_to_fpa(value, floatSort(to)), live, record);

  // Both endpoints are exact powers of two. Check the truncated value
  // before applying the SMT conversion, which is unspecified out of range.
  auto rtz = z3::to_expr(z, Z3_mk_fpa_rtz(z));
  auto truncated = z3::to_expr(z, Z3_mk_fpa_round_to_integral(z, rtz, value));
  auto bound = [&](double number) {
    auto raw = from.bits() == 32 ? z.bv_val(std::bit_cast<uint32_t>(float(number)), 32)
                                 : z.bv_val(std::bit_cast<uint64_t>(number), 64);
    return raw.mk_from_ieee_bv(value.get_sort());
  };
  auto limit = std::ldexp(1.0, to.bits() - (to.isSigned() ? 1 : 0));
  require(live, truncated >= bound(to.isSigned() ? -limit : 0) && truncated < bound(limit),
          "numeric", record, expr);
  auto integer = to.isSigned() ? Z3_mk_fpa_to_sbv(z, rtz, truncated, to.bits())
                               : Z3_mk_fpa_to_ubv(z, rtz, truncated, to.bits());
  return slots::extend(z3::to_expr(z, integer), to);
}
Term Translation::numeric(const Expr &expr, const Term &left, const Term &right, Term &live,
                          bool record) {
  const auto &type = expr.inputs.front().type;
  auto width = type.bits();
  bool fp = type.kind() == Kind::Float;
  auto operand = [&](const Term &word) {
    auto bits = slots::narrow(word, type);
    return fp ? bits.mk_from_ieee_bv(floatSort(type)) : bits;
  };
  auto finish = [&](const Term &value) {
    return fp ? floatWord(expr, value, live, record) : slots::extend(value, type);
  };
  auto a = operand(left), b = operand(right);
  switch (expr.op) {
  case Op::Add:
    return finish(a + b);
  case Op::Sub:
    return finish(a - b);
  case Op::Mul:
    return finish(a * b);
  case Op::BitAnd:
    return finish(a & b);
  case Op::BitOr:
    return finish(a | b);
  case Op::BitXor:
    return finish(a ^ b);
  case Op::Shl:
    return finish(z3::shl(a, b & z.bv_val(width - 1, width)));
  case Op::LShr:
    return finish(z3::lshr(a, b & z.bv_val(width - 1, width)));
  case Op::AShr:
    return finish(z3::ashr(a, b & z.bv_val(width - 1, width)));
  case Op::Div:
  case Op::Rem: {
    auto defined = right != z.bv_val(0, 64);
    if (type.isSigned()) {
      auto minimum = z.bv_val(uint64_t{1} << (width - 1), width);
      defined = defined && !(a == minimum && b == z.bv_val(-1, width));
    }
    require(live, defined, "division", record, expr);
    if (expr.op == Op::Div)
      return finish(fp || type.isSigned() ? a / b : z3::udiv(a, b));
    return finish(type.isSigned() ? z3::srem(a, b) : z3::urem(a, b));
  }
  case Op::Lt:
    return fp || type.isSigned() ? a < b : z3::ult(a, b);
  case Op::Le:
    return fp || type.isSigned() ? a <= b : z3::ule(a, b);
  case Op::Gt:
    return fp || type.isSigned() ? a > b : z3::ugt(a, b);
  case Op::Ge:
    return fp || type.isSigned() ? a >= b : z3::uge(a, b);
  default:
    throw Error("unsupported", "operation outside the numeric fragment");
  }
}

Term Translation::induction(const Expr &expr, const Terms &args, Term &live) {
  if (expr.type.indirect())
    throw Error("unsupported", "a symbolic checkpoint requires an inline accumulator");
  auto source = eval(expr.inputs.at(0), args, nullptr, live);
  const auto &type = expr.inputs[0].type;
  bool each = expr.op == Op::Each;
  auto at = [&](const Expr &body, const Term &index, const Term &state, Term &path,
                bool record = true) {
    bool step = each && &body == &expr.inputs.at(2);
    locals.push_back(index);
    if (step)
      locals.push_back(element(type, source, index));
    locals.push_back(state);
    auto value = eval(body, args, nullptr, path, record);
    locals.pop_back();
    locals.pop_back();
    if (step)
      locals.pop_back();
    return value;
  };

  // The bound and initial value are executable operations even for zero trips.
  // Every reachable loop entry must satisfy a well-defined invariant.
  auto count = each ? slots::slice(source, type.collection() ? 2 : 1, 1) : source;
  require(live, z3::ule(count, z.bv_val(each ? MaxIterations : expr.number, 64)), "bounds",
          true, expr);
  auto initial = eval(expr.inputs.at(1), args, nullptr, live);
  auto starts = at(*invariant, z.bv_val(0, 64), initial, live);
  require(live, starts, "invariant_initial", true, *invariant);

  // Check an arbitrary valid checkpoint. Never assert its invariant globally:
  // an inconsistent annotation would then hide initiation failures. The
  // checkpoint only controls reachability of preservation and exit checks.
  auto index = slots::boundedWord<MaxIterations>(z, "loop_index");
  auto state = variable(z, "loop_state", expr.type);
  auto path = live && z3::ule(index, count) && slots::valid(state, expr.type);
  checkpoint.emplace(Checkpoint{count, index, state, {}});
  std::optional<SymbolicOutput> prefix;
  if (writer) {
    prefix.emplace(z, "loop");
    emitted = *prefix;
    checkpoint->outputLength = emitted.length;
    path = path && z3::ule(emitted.length, emitted.maximum());
  }
  auto holds = at(*invariant, index, state, path, false);
  path = path && holds;

  phase = "step";
  auto active = path && z3::ult(index, count);
  auto next = at(expr.inputs.at(2), index, state, active);
  // A fold can retain the previous witness or select the current index.
  // Keep the predicate as a possible partition of the complete obligation.
  if (next.is_ite() && ((z3::eq(next.arg(1), state) && z3::eq(next.arg(2), index)) ||
                        (z3::eq(next.arg(1), index) && z3::eq(next.arg(2), state))))
    choice = next.arg(0);
  auto preserved = at(*invariant, index + z.bv_val(1, 64), next, active);
  require(active, preserved, "invariant_step", true, *invariant);

  // Exit from the checkpoint at count, without evaluating another step.
  phase = "exit";
  if (prefix)
    emitted = std::move(*prefix);
  live = path && index == count;
  return state;
}

Term Translation::apply(NodeID id, const Expr &origin, const Terms &actuals, Term &live) {
  if (shared) {
    if (auto match = shared->find(id); match != shared->end()) {
      z3::expr_vector args(z);
      for (const auto &value : actuals)
        args.push_back(value);
      // Arguments have already been evaluated in order. Preserve a possible
      // earlier failure, and propagate this call's guard before continuing.
      auto zero = z.bv_val(0, 8);
      auto code = match->second.guard(args);
      sharedFailure = z3::ite(live, code, sharedFailure.value_or(zero));
      live = live && code == zero;
      auto value = match->second.result(args);
      assumptions = assumptions && z3::implies(live, slots::valid(value, origin.type));
      return value;
    }
  }
  auto it = callees.find(id);
  if (it == callees.end()) {
    if (!bodies)
      throw Error("unsupported", "missing callee contract", id.str());
    // Function bodies are closed over their own arguments and lexical locals.
    // The byte input, output cursor and path guards belong to the whole call.
    return invoke(bodies->at(id), actuals, live);
  }

  const auto &cases = it->second;
  if (auto index = cases.front().descent) {
    // The induction hypothesis covers strictly smaller canonical trees.
    // Always record this guard before using the hypothetical return.
    auto childCount = slots::slice(actuals.at(*index), 1, 1);
    auto parentCount = slots::slice(frame.args.at(*index), 1, 1);
    require(live, z3::ult(childCount, parentCount), "structural_descent", true, origin);
  }
  application = &origin;
  Terms applies;
  for (const auto &spec : cases)
    applies.push_back(eval(spec.pre, actuals, nullptr, live));
  application = nullptr;
  auto covered = applies.front();
  for (size_t i = 1; i < applies.size(); ++i)
    covered = covered || applies[i];
  require(live, covered, "callee_precondition", true, origin);

  // The standalone postcondition only holds for a fresh entry. Execute
  // the checked closed body at this exact call site, retaining the current
  // arena, output cursor and path guard. Never assume that postcondition
  // or identify separate invocations by equality of their arguments.
  if (cases.front().expansion) {
    application = &origin;
    auto value = invoke(*cases.front().expansion, actuals, live);
    application = nullptr;
    return value;
  }

  // Only the read-only memory fragment reaches this path. Repeated applications
  // to identical terms use the same immutable arrays, return and output slice.
  CallKey key{id, {}};
  for (const auto &arg : actuals)
    key.second.push_back(arg.id());
  auto found = invocations.find(key);
  if (found == invocations.end()) {
    auto suffix = prefix + std::to_string(calls++);
    Invocation call{actuals, variable(z, "return_" + suffix, origin.type), {}};
    if (cases.front().output)
      call.chunk.emplace(z, suffix);
    found = invocations.emplace(std::move(key), std::move(call)).first;
  }
  const auto &call = found->second;
  relate(id, call, live);
  auto valid = slots::valid(call.result, origin.type);
  if (call.chunk) {
    valid = valid && z3::ule(call.chunk->length, call.chunk->maximum());
    observed = &*call.chunk;
  }
  // An inactive case may have a partial postcondition. Neither the guards
  // nor the truth of that predicate can constrain values outside its domain.
  for (size_t i = 0; i < cases.size(); ++i) {
    auto defined = valid;
    auto prior = budget;
    // Facts connecting a table lookup to its dense entry can depend on
    // the callee's bound proof index. Instantiate them at the same index
    // and under the same coverage guard as the rest of the guarantee.
    auto enclosing = assumptions;
    assumptions = z.bool_val(true);
    inSummary = true;
    auto post = eval(cases[i].post, actuals, &call.result, defined, false);
    inSummary = false;
    auto active = cases.size() == 1 ? live : live && applies[i];
    auto guarantee = defined && post;
    if (!assumptions.is_true())
      guarantee = guarantee && assumptions;
    assumptions = enclosing;
    if (parameter) {
      Indexed theorem{active, *parameter, guarantee, prior - budget};
      parameter.reset();
      indexed[call.result.id()].push_back(theorem);
      if (call.chunk)
        indexed[call.chunk->segments.front().bytes.id()].push_back(theorem);
      guarantee = theorem.at(*arbitrary);
    }
    assumptions = assumptions && z3::implies(active, guarantee);
  }
  observed = &emitted;
  if (call.chunk)
    append(live, call.chunk->length, call.chunk->segments.front().bytes, origin);
  return call.result;
}

void Translation::relate(NodeID id, const Invocation &call, const Term &live) {
  // Two syntactically different argument tuples may coincide on a path.
  // Generate bounded congruence implications in evaluation order. The
  // invocations map owns the referenced records for this entire translation.
  if (!congruences)
    return;
  auto &earlier = previous[id];
  for (const auto &[other, reached] : earlier) {
    if (other == &call)
      continue;
    auto equal = live && reached;
    for (size_t i = 0; i < call.args.size(); ++i)
      equal = equal && call.args[i] == other->args[i];
    auto same = call.result == other->result;
    if (call.chunk) {
      // The unobservable tails can always be chosen equal. Each caller
      // still pays for the bytes at its own position in the output.
      same = same && call.chunk->length == other->chunk->length &&
             call.chunk->segments.front().bytes == other->chunk->segments.front().bytes;
    }
    assumptions = assumptions && z3::implies(equal, same);
    if (!--congruences)
      break;
  }
  if (earlier.size() < CongruenceLimit)
    earlier.emplace_back(&call, live);
}

Term Translation::Indexed::at(const Term &index) const {
  z3::expr_vector from(index.ctx()), to(index.ctx());
  from.push_back(parameter);
  to.push_back(index);
  auto copy = formula;
  return copy.substitute(from, to);
}

void Translation::specialize(const Term &subject, const Term &index) {
  if (!instances || !arbitrary || z3::eq(index, *arbitrary))
    return;
  auto found = indexed.find(subject.id());
  if (found == indexed.end())
    return;
  for (const auto &theorem : found->second) {
    // Extra instances only strengthen a previously established guarantee.
    // Omitting one can cost a proof, never justify a new one.
    if (!instances || theorem.cost > instanceBudget)
      break;
    --instances;
    instanceBudget -= theorem.cost;
    assumptions = assumptions && z3::implies(theorem.active, theorem.at(index));
  }
}

Term Translation::outputAt(const Term &index) {
  auto result = emitted.at(index, budget);
  for (const auto &part : emitted.segments)
    if (part.bytes.is_array() && indexed.contains(part.bytes.id())) {
      // Output positions are local to the producing call. Its theorem is
      // total even outside the slice, including modular subtraction here.
      auto zero = part.begin.is_numeral() && part.begin.get_numeral_uint64() == 0;
      specialize(part.bytes, zero ? index : index - part.begin);
    }
  return result;
}

Term Translation::failureCode() const {
  auto code = sharedFailure.value_or(z.bv_val(0, 8));
  for (const auto &failure : failures) {
    if (failure.reason == "callee_precondition")
      continue;
    auto reason = guardCode(failure.reason);
    if (!reason)
      throw Error("unsupported", "unmodeled runtime guard " + failure.reason);
    // Each condition already excludes every earlier failure on its path.
    code = z3::ite(failure.condition, z.bv_val(reason, 8), code);
  }
  return code;
}

Term Translation::uncovered() const {
  auto missing = z.bool_val(false);
  for (const auto &failure : failures)
    if (failure.reason == "callee_precondition")
      missing = missing || failure.condition;
  return missing;
}
} // namespace graphc::detail::symbolic
