#include "Slots.h"
#include <algorithm>

namespace graphc::detail::slots {
namespace {
Term word(z3::context &z, uint64_t value) { return z.bv_val(value, 64); }

// Match the row network in lowering. Each fixed displacement is cheap to
// simplify, including projections out of a recently constructed subtree.
// Only live values matter and a live count is at most the node capacity.
Term shiftRows(Term data, const Type &type, const Term &count, bool right = false) {
  auto &z = data.ctx();
  for (size_t step = 1; step <= type.nodeCapacity(); step *= 2) {
    auto bits = step * type.nodeWidth() * 64;
    auto enabled = (count & word(z, step)) != word(z, 0);
    data =
        z3::ite(enabled, right ? z3::lshr(data, int(bits)) : z3::shl(data, int(bits)), data);
  }
  return data;
}
} // namespace

Term validVariant(const Term &words, const Type &type) {
  auto &z = words.ctx();
  auto stride = type.nodeWidth(), capacity = type.nodeCapacity();
  auto length = type.recursive() ? slice(words, 1, 1) : word(z, 1);
  auto constraint = z3::uge(length, word(z, 1)) && z3::ule(length, word(z, capacity));
  // Check each active row once. A positive child span advances the cursor
  // strictly, so these local equalities cover exactly one finite tree.
  for (size_t i = 0; i < capacity; ++i) {
    auto row = slice(words, i * stride, stride);
    auto tag = slice(row, 0, 1);
    auto wellFormed = z3::ult(tag, word(z, type.labels().size()));
    auto arity = word(z, 0);
    size_t maxChildren = 0;
    for (size_t k = 0; k < type.labels().size(); ++k) {
      auto selected = tag == word(z, k);
      size_t children = 0;
      for (auto &field : type.caseFields(k)) {
        if (field.self()) {
          ++children;
          continue;
        }
        auto &part = type.part(field.index);
        auto data = slice(row, type.offset(field.index), part.width());
        wellFormed = wellFormed && z3::ite(selected, valid(data, part),
                                           data == z.bv_val(0, 64 * part.width()));
      }
      if (children)
        arity = z3::ite(selected, word(z, children), arity);
      maxChildren = std::max(maxChildren, children);
    }
    if (type.recursive()) {
      auto end = word(z, i + 1);
      for (size_t j = 0; j < maxChildren; ++j) {
        auto step = word(z, 0);
        for (size_t p = i + 1; p < capacity; ++p)
          step = z3::ite(end == word(z, p), slice(words, p * stride + 1, 1), step);
        auto hasChild = z3::ult(word(z, j), arity);
        wellFormed = wellFormed && z3::implies(hasChild, z3::ult(end, length) &&
                                                             z3::ugt(step, word(z, 0)) &&
                                                             z3::ule(step, length - end));
        end = z3::ite(hasChild, end + step, end);
      }
      wellFormed = wellFormed && slice(row, 1, 1) == end - word(z, i);
    }
    constraint = constraint && z3::ite(z3::ult(word(z, i), length), wellFormed,
                                       row == z.bv_val(0, 64 * stride));
  }
  return constraint;
}

Term makeVariant(const Type &type, size_t tag, const std::vector<Term> &inputs, Term &fits) {
  auto &z = fits.ctx();
  auto &fields = type.caseFields(tag);
  auto size = word(z, 1);
  auto children = z.bv_val(0, 64 * type.width());
  std::vector<Term> payload;
  for (size_t i = 0; i < type.length(); ++i)
    payload.push_back(z.bv_val(0, 64 * type.part(i).width()));
  for (size_t i = 0; i < fields.size(); ++i) {
    if (fields[i].self()) {
      children = children | shiftRows(inputs.at(i), type, size, true);
      size = size + slice(inputs.at(i), 1, 1);
    } else
      payload[fields[i].index] = inputs.at(i);
  }
  auto result = word(z, tag);
  if (type.recursive())
    result = z3::concat(result, size);
  for (auto &value : payload)
    result = z3::concat(result, value);
  if (!type.recursive())
    return result;
  fits = z3::ule(size, word(z, type.nodeCapacity()));
  return z3::concat(result, z.bv_val(0, 64 * (type.width() - type.nodeWidth()))) | children;
}

Term caseField(const Term &value, const Type &type, size_t tag, size_t index) {
  const auto &fields = type.caseFields(tag);
  if (!fields.at(index).self())
    return part(value, type, fields[index].index);
  auto &z = value.ctx();
  auto result = shiftRows(value, type, word(z, 1));
  for (size_t i = 0; i < index; ++i)
    if (fields[i].self())
      result = shiftRows(result, type, slice(result, 1, 1));
  auto tail = word(z, type.nodeCapacity()) - slice(result, 1, 1);
  return result & shiftRows(z.bv_val(-1, type.width() * 64), type, tail);
}
} // namespace graphc::detail::slots
