#pragma once
#include "graphc/Semantics/Type.h"
#include <bit>
#include <z3++.h>

namespace graphc::detail::slots {
using Term = z3::expr;
using Kind = Type::Kind;

// The length and checkpoint domains include their upper endpoint. Expose all
// bits through that endpoint to Z3, then use ordinary i64 arithmetic. The
// caller must still check the bound, since this can encode larger numbers too.
template <uint64_t Maximum> inline Term boundedWord(z3::context &z, const char *name) {
  constexpr auto width = std::bit_width(Maximum);
  static_assert(width > 0 && width < 64);
  return z3::zext(z.bv_const(name, width), 64 - width);
}

// A composite is one bit-vector in canonical frame order, first word most
// significant. A Boolean is a logical expression outside its enclosing value.
inline Term pack(const Term &value) {
  auto &z = value.ctx();
  return value.is_bool() ? z3::ite(value, z.bv_val(1, 64), z.bv_val(0, 64)) : value;
}

inline Term slice(const Term &words, size_t start, size_t width) {
  auto end = words.get_sort().bv_size() - 64 * start;
  return words.extract(end - 1, end - 64 * width);
}
// Operations use the declared precision. Expressions and frames always carry
// a full word, sign extended only for signed integer types.
inline Term narrow(const Term &word, const Type &type) {
  return type.bits() == 64 ? word : word.extract(type.bits() - 1, 0);
}
inline Term extend(const Term &bits, const Type &type) {
  auto extra = 64 - type.bits();
  if (!extra)
    return bits;
  return type.isSigned() ? z3::sext(bits, extra) : z3::zext(bits, extra);
}
inline Term unicode(const Term &word) {
  auto &z = word.ctx();
  return z3::ule(word, z.bv_val(0x10ffff, 64)) &&
         (z3::ult(word, z.bv_val(0xd800, 64)) || z3::uge(word, z.bv_val(0xe000, 64)));
}

// Payloads are packed with the first element in the most significant bits.
// Shifting by whole elements preserves nested layouts without a quadratic
// selection table. The caller has already checked lengths and indices.
inline Term payload(const Term &value, const Type &type) {
  return slice(value, 1, type.width() - 1);
}
inline Term distance(const Term &count, const Type &type) {
  // The maximum valid shift is the full payload, including when slicing
  // zero elements at the end. Expose only that many count bits to the solver.
  auto width = static_cast<unsigned>(64 * (type.width() - 1));
  auto bits = std::bit_width(width);
  auto stride = static_cast<unsigned>(64 * type.part(0).width());
  auto shift = count.extract(bits - 1, 0) * count.ctx().bv_val(stride, bits);
  return z3::zext(shift, width - bits);
}
inline Term join(const Term &left, const Type &type, const Term &right, const Term &count) {
  auto length = slice(left, 0, 1);
  auto a = payload(left, type);
  auto b = right;
  auto width = a.get_sort().bv_size(), other = b.get_sort().bv_size();
  if (other > width)
    b = b.extract(other - 1, other - width);
  if (other < width)
    b = z3::concat(b, left.ctx().bv_val(0, width - other));
  // Every unused element in the left operand is zero.
  return z3::concat(length + count, a | z3::lshr(b, distance(length, type)));
}
inline Term subrange(const Term &value, const Type &type, const Term &start,
                     const Term &count) {
  auto data = payload(value, type);
  auto bits = data.get_sort().bv_size();
  auto tail = value.ctx().bv_val(static_cast<unsigned>(type.length()), 64) - count;
  auto mask = z3::shl(value.ctx().bv_val(-1, bits), distance(tail, type));
  return z3::concat(count, z3::shl(data, distance(start, type)) & mask);
}

inline Term part(const Term &value, const Type &type, size_t index) {
  auto words = slice(value, type.offset(index), type.part(index).width());
  return type.part(index) == Type::Bool ? words == value.ctx().bv_val(1, 64) : words;
}
inline Term change(const Term &words, const Type &type, size_t index, const Term &value) {
  auto first = type.offset(index);
  auto after = first + type.part(index).width();
  auto result = pack(value);
  if (first)
    result = z3::concat(slice(words, 0, first), result);
  if (after < type.width())
    result = z3::concat(result, slice(words, after, type.width() - after));
  return result;
}
inline Term isOk(const Term &value) {
  return slice(value, 0, 1) == value.ctx().bv_val(1, 64);
}
inline Term result(const Type &type, bool ok, const Term &value) {
  auto &z = value.ctx();
  auto other = z.bv_val(0, 64 * type.part(ok ? 1 : 0).width());
  auto payload = ok ? z3::concat(pack(value), other) : z3::concat(other, pack(value));
  return z3::concat(z.bv_val(ok ? 1 : 0, 64), payload);
}

Term validVariant(const Term &, const Type &);
Term makeVariant(const Type &, size_t tag, const std::vector<Term> &inputs, Term &fits);
Term caseField(const Term &, const Type &, size_t tag, size_t index);

// Apply to *raw* words, before projecting Boolean fields. A free SMT variable
// may otherwise carry impossible enum discriminants or nonzero padding.
inline Term valid(const Term &words, const Type &type) {
  auto &z = words.ctx();
  if (words.is_bool() || type == Type::I64 || type == Type::U64)
    return z.bool_val(true);
  if (type.numeric()) {
    auto bits = narrow(words, type);
    auto canonical = words == extend(bits, type);
    if (type.kind() == Kind::Integer)
      return canonical;
    auto sign = type.bits() - 1;
    auto exponent = type.bits() == 32 ? 8u : 11u;
    auto finite = bits.extract(sign - 1, sign - exponent) != z.bv_val(-1, exponent);
    return canonical && finite && bits != z.bv_val(uint64_t{1} << sign, type.bits());
  }
  if (type.kind() == Kind::Boolean)
    return z3::ule(words, z.bv_val(1, 64));
  if (type.kind() == Kind::Variant)
    return validVariant(words, type);
  if (type.kind() == Kind::Enum)
    return z3::ult(words, z.bv_val(static_cast<unsigned>(type.length()), 64));
  auto constraint = z.bool_val(true);
  bool variant = type.kind() == Kind::Result;
  if (variant)
    constraint = z3::ule(slice(words, 0, 1), z.bv_val(1, 64));
  if (type.sequence())
    constraint =
        z3::ule(slice(words, 0, 1), z.bv_val(static_cast<unsigned>(type.length()), 64));
  for (size_t i = 0; i < type.length(); ++i) {
    auto width = type.part(i).width();
    auto child = slice(words, type.offset(i), width);
    auto wellFormed = valid(child, type.part(i));
    if (variant) {
      auto active = i ? !isOk(words) : isOk(words);
      wellFormed = z3::ite(active, wellFormed, child == z.bv_val(0, 64 * width));
    } else if (type.sequence()) {
      auto active = z3::ult(z.bv_val(static_cast<unsigned>(i), 64), slice(words, 0, 1));
      if (type.kind() == Kind::String)
        wellFormed = unicode(child);
      wellFormed = z3::ite(active, wellFormed, child == z.bv_val(0, 64 * width));
    }
    constraint = constraint && wellFormed;
  }
  return constraint;
}
inline Value concrete(const z3::model &model, const Term &symbol, const Type &type) {
  auto value = model.eval(symbol, true);
  if (value.is_bool())
    return value.is_true();
  std::vector<int64_t> slots;
  for (size_t i = 0; i < type.width(); ++i) {
    auto lane = model.eval(slice(value, i, 1), true);
    slots.push_back(std::bit_cast<int64_t>(lane.get_numeral_uint64()));
  }
  return type.expand(slots);
}
} // namespace graphc::detail::slots
