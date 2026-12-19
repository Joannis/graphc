#include "Device.h"
#include "ScalarFP.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Runtime/Protocol.h"

namespace graphc::detail::device {
using enum Element;
namespace {
size_t address(const Cell &cell, size_t width) {
  require(cell.type == Unsigned && cell.linear && cell.linear->stride == width &&
              cell.linear->offset < width,
          "memory access is not confined to the current row");
  return cell.linear->offset;
}
} // namespace

Lane::Lane(symbolic::Inputs &frame, const Signature &sig, std::string name)
    : signature(sig), z(frame.z), scalar(acceleratorScalar(sig)), stage(std::move(name)),
      outputs(sig.result.width()), nanPath(z.bool_val(false)) {
  for (size_t j = 0; j < frame.args.size(); ++j) {
    auto packed = slots::pack(frame.args[j]);
    auto &column = columns.emplace_back();
    for (size_t i = 0; i < sig.parameters[j].width(); ++i)
      column.push_back(slots::slice(packed, i, 1).extract(31, 0));
  }
}
void Lane::count() { require(++operations <= 32768, "kernel operation limit"); }
Cell Lane::literal(uint32_t value) {
  return {Unsigned, z.bv_val(value, 32), Linear{0, value}};
}
Cell Lane::index() { return {Unsigned, z.bv_const("device_lane", 32), Linear{1, 0}}; }
Cell Lane::cast(const Cell &input, Element to) {
  require(input.type == Unsigned && (to == Signed || (to == Float && scalar == Type::F32)) &&
              !input.address(),
          "invalid bitcast");
  return {to, input.value};
}
Cell Lane::load(size_t column, const Cell &at) {
  require(column < columns.size(), "invalid load binding");
  auto &words = columns[column];
  return {Unsigned, words[address(at, words.size())]};
}
void Lane::store(size_t column, const Cell &at, const Cell &value) {
  require(column == columns.size() &&
              value.type == (scalar == Type::F32 ? Float : Unsigned) && !value.address(),
          "invalid store binding or data type");
  auto &out = outputs[address(at, outputs.size())];
  require(!out, "multiple writes to one output word");
  out = value.value;
}
Cell Lane::select(const Cell &predicate, const Cell &yes, const Cell &no) {
  require(predicate.type == Bool && yes.type == no.type && !yes.address() && !no.address(),
          "invalid select types");
  return {yes.type, z3::ite(predicate.value, yes.value, no.value)};
}
Cell Lane::binary(std::string_view op, const Cell &left, const Cell &right, bool ordered) {
  require(left.type == right.type, "mixed operand types");
  auto type = left.type;
  auto x = left.value, y = right.value;
  auto boolean = [](Term test) { return Cell{Bool, std::move(test)}; };
  if (left.address() || right.address()) {
    require(type == Unsigned && left.linear && right.linear, "data-dependent row address");
    auto a = *left.linear, b = *right.linear;
    Linear result{};
    if (op == "+") {
      result = {a.stride + b.stride, a.offset + b.offset};
    } else {
      require(op == "*" && (!a.stride || !b.stride), "nonlinear row address");
      result = {a.stride * b.offset + b.stride * a.offset, a.offset * b.offset};
    }
    // With nonnegative coefficients checking the last active lane covers
    // all smaller batches too. No intermediate may wrap a u32 address.
    require(result.stride && result.stride <= UINT32_MAX && result.offset <= UINT32_MAX &&
                result.stride * (protocol::MaxGrid - 1) + result.offset <= UINT32_MAX,
            "row address overflow or lost lane dependency");
    return {Unsigned, op == "+" ? x + y : x * y, result};
  }
  if (type == Bool) {
    if (op == "&&")
      return boolean(x && y);
    if (op == "||")
      return boolean(x || y);
    if (op == "==")
      return boolean(x == y);
    if (op == "!=")
      return boolean(x != y);
    unsupported("invalid predicate operator");
  }
  bool fp = type == Float;
  if (fp) {
    floating = true;
    auto sort = z.fpa_sort(8, 24);
    x = x.mk_from_ieee_bv(sort);
    y = y.mk_from_ieee_bv(sort);
  }
  if (op == "==")
    return boolean(fp ? z3::fp_eq(x, y) : x == y);
  if (op == "!=") {
    if (fp && ordered)
      return boolean(!x.mk_is_nan() && !y.mk_is_nan() && !z3::fp_eq(x, y));
    return boolean(fp ? !z3::fp_eq(x, y) : x != y);
  }
  if (op == "<")
    return boolean(type == Unsigned ? z3::ult(x, y) : x < y);
  if (op == ">")
    return boolean(type == Unsigned ? z3::ugt(x, y) : x > y);
  if (op == "<=")
    return boolean(type == Unsigned ? z3::ule(x, y) : x <= y);
  if (op == ">=")
    return boolean(type == Unsigned ? z3::uge(x, y) : x >= y);

  require(type != Signed, "signed device arithmetic");
  if (op == "+" || op == "-" || op == "*") {
    auto value = op == "+" ? x + y : op == "-" ? x - y : x * y;
    if (fp) {
      // Neither sign of zero can be distinguished by +, -, *, comparison
      // or select once result zeros are canonical. Reject any bitcast back
      // to integer except the final output transfer. Division would break
      // this equivalence and is deliberately outside this interpreter.
      auto bits = symbolic::floatBits(value, z.bool_val(true), nanPath,
                                      stage + "_nan_" + std::to_string(operations));
      value = z3::ite(value.mk_is_zero(), z.bv_val(0, 32), bits);
    }
    return {type, value};
  }
  require(type == Unsigned, "invalid device arithmetic type");
  if (op == "&")
    return {type, x & y};
  if (op == "|")
    return {type, x | y};
  if (op == "^")
    return {type, x ^ y};
  unsupported("unmodeled device operator");
}

LLVMResult Lane::finish() {
  std::optional<Term> word;
  for (auto &entry : outputs) {
    require(entry.has_value(), "missing output word");
    auto value = *entry;
    // The device adapters map negative zero to the canonical graph slot.
    if (scalar == Type::F32)
      value = z3::ite(value == z.bv_val(0x80000000u, 32), z.bv_val(0, 32), value);
    value = scalar == Type::I32 ? z3::sext(value, 32) : z3::zext(value, 32);
    word = word ? z3::concat(*word, value) : value;
  }
  require(word.has_value(), "empty kernel result");
  return {*word,   z.bool_val(true), z.bv_val(0, 8), z.bool_val(false), z.bool_val(false),
          nanPath, operations,       floating};
}
} // namespace graphc::detail::device
