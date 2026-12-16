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

// Apply to *raw* words, before projecting Boolean fields. A free SMT variable
// may otherwise carry impossible enum discriminants or nonzero padding.
inline Term valid(const Term &words, const Type &type) {
  auto &z = words.ctx();
  if (type.kind() == Kind::Integer || words.is_bool())
    return z.bool_val(true);
  if (type.kind() == Kind::Boolean)
    return z3::ule(words, z.bv_val(1, 64));
  if (type.kind() == Kind::Enum)
    return z3::ult(words, z.bv_val(static_cast<unsigned>(type.length()), 64));
  auto constraint = z.bool_val(true);
  bool variant = type.kind() == Kind::Result;
  if (variant)
    constraint = z3::ule(slice(words, 0, 1), z.bv_val(1, 64));
  for (size_t i = 0; i < type.length(); ++i) {
    auto width = type.part(i).width();
    auto child = slice(words, type.offset(i), width);
    auto wellFormed = valid(child, type.part(i));
    if (variant) {
      auto active = i ? !isOk(words) : isOk(words);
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
