#include "Sampling.h"
#include "../Semantics/Sites.h"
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

// Each leaf is addressed by its static offset. Changing the active variant
// never shifts the sequence used for later fields or parameters.
Value sample(const Type &type, int64_t seed, size_t i, size_t j) {
  using Kind = Type::Kind;
  auto bits = [&] { return sampleBits(seed, i, j); };
  auto boundary = i < Boundaries.size();
  auto flag = [&] { return boundary ? (i + j) % 2 != 0 : (bits() & 1) != 0; };
  auto nested = [&](size_t n) { return sample(type.part(n), seed, i, j + type.offset(n)); };
  switch (type.kind()) {
  case Kind::Integer:
    if (!boundary)
      return std::bit_cast<int64_t>(bits());
    return Boundaries[(i + Boundaries.size() - (j % Boundaries.size())) % Boundaries.size()];
  case Kind::Boolean:
    return flag();
  case Kind::Enum:
    return type.labels()[(boundary ? i + j : bits()) % type.length()];
  case Kind::Array: {
    Array result;
    for (size_t n = 0; n < type.length(); ++n)
      result.push_back(nested(n));
    return result;
  }
  case Kind::Record: {
    Object result;
    for (size_t n = 0; n < type.length(); ++n)
      result.emplace(type.labels()[n], nested(n));
    return result;
  }
  case Kind::Result: {
    size_t n = flag() ? 0 : 1;
    return Object{{type.labels()[n], nested(n)}};
  }
  }
  throw Error("type", "unknown sampled type");
}

struct Evaluation {
  const Array &args;
  const Value &result;
  std::string_view input, output;
  std::vector<Value> locals{};
  size_t remaining = 65536;

  const Expr *failed = nullptr;

  Value evaluate(const Expr &expr) try {
    if (remaining < expr.type.width())
      throw Error("predicate_limit", "property predicate exceeded 65536 scalar slots");
    remaining -= expr.type.width();
    auto child = [&](size_t index) { return evaluate(expr.inputs.at(index)); };
    switch (expr.op) {
    case Op::Boolean:
      return expr.number != 0;
    case Op::Integer:
      return expr.number;
    case Op::Result:
      return result;
    case Op::OutputLength:
      return output.size();
    case Op::InputLength:
      return input.size();
    case Op::OutputByte:
    case Op::Byte: {
      auto index = static_cast<uint64_t>(child(0).integer());
      auto data = expr.op == Op::Byte ? input : output;
      if (index >= data.size())
        throw Error("predicate_bounds", "invalid byte index in property predicate");
      return static_cast<unsigned char>(data[index]);
    }
    case Op::Argument:
      return args.at(expr.number);
    case Op::Local:
      return locals.at(locals.size() - 1 - expr.number);
    case Op::Constant:
    case Op::Literal: {
      std::vector<int64_t> slots;
      for (const auto &literal : expr.inputs)
        slots.push_back(literal.number);
      return expr.type.expand(slots);
    }
    case Op::Array: {
      Array values;
      for (auto &item : expr.inputs)
        values.push_back(evaluate(item));
      return values;
    }
    case Op::Record: {
      Object fields;
      for (size_t i = 0; i < expr.inputs.size(); ++i)
        fields.emplace(expr.type.labels()[i], child(i));
      return fields;
    }
    case Op::Length:
      return child(0).array().size();
    case Op::At:
    case Op::Put: {
      auto values = child(0).array();
      auto index = static_cast<uint64_t>(child(1).integer());
      auto item = expr.op == Op::Put ? child(2) : Value{};
      if (index >= values.size())
        throw Error("predicate_bounds", "invalid array index in property predicate");
      if (expr.op == Op::At)
        return values[index];
      values[index] = std::move(item);
      return values;
    }
    case Op::Field:
    case Op::With: {
      auto fields = child(0).object();
      auto &target = fields.at(expr.inputs[0].type.labels().at(expr.number));
      if (expr.op == Op::Field)
        return target;
      target = child(1);
      return fields;
    }
    case Op::Ok:
    case Op::Error:
      return Object{{expr.op == Op::Ok ? "ok" : "error", child(0)}};
    case Op::IsOk:
      return child(0).find("ok") != nullptr;
    case Op::Unwrap:
    case Op::UnwrapError: {
      auto value = child(0);
      if (auto *payload = value.find(expr.op == Op::Unwrap ? "ok" : "error"))
        return *payload;
      throw Error("predicate_variant", "incorrect result variant in property predicate");
    }
    case Op::Let: {
      auto bound = child(0);
      locals.push_back(std::move(bound));
      auto body = child(1);
      locals.pop_back();
      return body;
    }
    case Op::Fold: {
      auto count = child(0).integer();
      if (count < 0 || count > expr.number)
        throw Error("predicate_bounds", "invalid iteration count in property predicate");
      auto state = child(1);
      for (int64_t i = 0; i < count; ++i) {
        locals.emplace_back(i);
        locals.push_back(std::move(state));
        state = child(2);
        locals.pop_back();
        locals.pop_back();
      }
      return state;
    }
    case Op::Not:
      return !child(0).boolean();
    case Op::If:
      return child(0).boolean() ? child(1) : child(2);
    case Op::Call:
    case Op::ProofIndex:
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
    case Op::BitAnd:
      return a & b;
    case Op::BitOr:
      return a | b;
    case Op::BitXor:
      return a ^ b;
    case Op::Shl:
      return std::bit_cast<int64_t>(ua << (ub & 63));
    case Op::LShr:
      return std::bit_cast<int64_t>(ua >> (ub & 63));
    case Op::AShr:
      return a >> (ub & 63);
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
  } catch (const Error &) {
    if (!failed)
      failed = &expr;
    throw;
  }
};
} // namespace

std::vector<Array> samples(const Signature &sig, int64_t seed, size_t count) {
  if (!count || count > protocol::MaxCases)
    throw Error("limit", "expected 1..256 test cases");
  std::vector<Array> inputs(count);
  for (size_t i = 0; i < count; ++i) {
    inputs[i].reserve(sig.parameters.size());
    size_t offset = 0;
    for (const auto &type : sig.parameters) {
      inputs[i].push_back(sample(type, seed, i, offset));
      offset += type.width();
    }
  }
  return inputs;
}

bool evaluateProperty(const Expr &predicate, const Value &source, const Array &args,
                      const Value &result, std::string_view input, std::string_view output) {
  Evaluation evaluation{args, result, input, output};
  try {
    return evaluation.evaluate(predicate).boolean();
  } catch (Error &error) {
    if (evaluation.failed)
      error.location =
          sourceLocation("predicate", source, expressionSite(predicate, *evaluation.failed));
    throw;
  }
}
} // namespace graphc::detail
