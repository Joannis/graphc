#include "Sampling.h"
#include "graphc/Runtime/Protocol.h"
#include <array>
#include <bit>
#include <limits>

namespace graphc::detail {
namespace {
constexpr int64_t Min = std::numeric_limits<int64_t>::min();
constexpr int64_t Max = std::numeric_limits<int64_t>::max();
constexpr std::array<int64_t, 5> Boundaries{0, 1, -1, Min, Max};

uint64_t sampleBits(int64_t seed, size_t index, size_t argument) {
  auto digest = hash("test-sample", encode(Array{1, seed, index, argument}));
  uint64_t word = 0;
  for (size_t i = 0; i < 8; ++i)
    word = (word << 8) | digest.bytes[i];
  return word;
}

Value evaluate(const Expr &expr, const Array &args, const Value &result) {
  auto child = [&](size_t index) { return evaluate(expr.inputs.at(index), args, result); };
  switch (expr.op) {
  case Op::Boolean:
    return expr.number != 0;
  case Op::Integer:
    return expr.number;
  case Op::Result:
    return result;
  case Op::Argument:
    return args.at(expr.number);
  case Op::Not:
    return !child(0).boolean();
  case Op::If:
    return child(0).boolean() ? child(1) : child(2);
  case Op::Call:
  case Op::Assert:
    throw Error("predicate", "invalid operation in property predicate");
  default:
    break;
  }
  // Evaluate both operands before a Boolean operator. Only 'if' is lazy.
  auto left = child(0);
  auto right = child(1);
  switch (expr.op) {
  case Op::Eq:
    return left == right;
  case Op::Ne:
    return left != right;
  case Op::And:
    return left.boolean() && right.boolean();
  case Op::Or:
    return left.boolean() || right.boolean();
  default:
    break;
  }
  auto a = left.integer(), b = right.integer();
  auto ua = std::bit_cast<uint64_t>(a), ub = std::bit_cast<uint64_t>(b);
  switch (expr.op) {
  case Op::Add:
    return std::bit_cast<int64_t>(ua + ub);
  case Op::Sub:
    return std::bit_cast<int64_t>(ua - ub);
  case Op::Mul:
    return std::bit_cast<int64_t>(ua * ub);
  case Op::Div:
  case Op::Rem:
    if (!b || (a == Min && b == -1))
      throw Error("predicate_division", "undefined division in property predicate");
    return expr.op == Op::Div ? a / b : a % b;
  case Op::Lt:
    return a < b;
  case Op::Le:
    return a <= b;
  case Op::Gt:
    return a > b;
  case Op::Ge:
    return a >= b;
  default:
    throw Error("predicate", "unknown property operation");
  }
}
} // namespace

std::vector<Array> samples(const Signature &sig, int64_t seed, size_t count) {
  if (!count || count > protocol::MaxCases)
    throw Error("limit", "expected 1..256 test cases");
  std::vector<Array> inputs(count);
  for (size_t i = 0; i < count; ++i) {
    inputs[i].reserve(sig.parameters.size());
    for (size_t j = 0; j < sig.parameters.size(); ++j) {
      auto boolean = sig.parameters[j] == Type::Bool;
      if (i < Boundaries.size()) {
        auto slot = (i + Boundaries.size() - (j % Boundaries.size())) % Boundaries.size();
        if (boolean)
          inputs[i].emplace_back((i + j) % 2 != 0);
        else
          inputs[i].emplace_back(Boundaries[slot]);
      } else {
        auto bits = sampleBits(seed, i, j);
        if (boolean)
          inputs[i].emplace_back((bits & 1) != 0);
        else
          inputs[i].emplace_back(std::bit_cast<int64_t>(bits));
      }
    }
  }
  return inputs;
}

bool evaluateProperty(const Expr &predicate, const Array &args, const Value &result) {
  return evaluate(predicate, args, result).boolean();
}
} // namespace graphc::detail
