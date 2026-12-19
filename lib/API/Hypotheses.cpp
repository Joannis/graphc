#include "../Verification/Sampling.h"
#include "Inference.h"
#include <algorithm>
#include <bit>

namespace graphc::api::construction {
void scalarDomain(const Signature &sig) {
  auto scalar = [](const Type &t) { return t == Type::I64 || t == Type::Bool; };
  if (sig.effects != Effects{} || !sig.capabilities.empty() || !scalar(sig.result) ||
      !std::ranges::all_of(sig.parameters, scalar) || sig.parameters.size() > 8)
    throw Error("unsupported",
                "expected a pure function of up to eight bool or i64 parameters");
}

namespace {
Array zero(const Signature &sig) {
  Array result;
  for (auto &t : sig.parameters)
    result.emplace_back(t == Type::I64 ? Value(0) : Value(false));
  return result;
}
Value arg(size_t index) { return Array{"arg", index}; }
Value flip(Value v) { return v == Value(false) ? Value(true) : Value(1); }

// Interpolate a modular quadratic using only the observed input/output
// table. Unsigned arithmetic implements the specified wrap at each step.
// The solver later checks the hypothesis at *all* inputs.
std::optional<Value> interpolate(const Signature &sig, const std::vector<Example> &samples) {
  if (sig.result != Type::I64 ||
      std::ranges::find(sig.parameters, Type::Bool) != sig.parameters.end())
    return {};
  auto read = [&](const Array &args) -> std::optional<uint64_t> {
    for (auto &sample : samples)
      if (sample.args == args)
        return static_cast<uint64_t>(sample.expected.integer());
    return {};
  };
  auto origin = zero(sig);
  auto intercept = read(origin);
  if (!intercept)
    return {};
  std::vector<uint64_t> delta;
  for (size_t i = 0; i < origin.size(); ++i) {
    auto x = origin;
    x[i] = 1;
    auto first = read(x);
    if (!first)
      return {};
    delta.push_back(*first - *intercept);
  }
  Value term;
  auto sum = [&](uint64_t k, Value factor) {
    if (!k)
      return;
    if (k != 1)
      factor = Array{"mul", std::bit_cast<int64_t>(k), std::move(factor)};
    term = term.isNull() ? std::move(factor)
                         : Value(Array{"add", std::move(term), std::move(factor)});
  };
  for (size_t i = 0; i < origin.size(); ++i) {
    auto x = origin;
    x[i] = 2;
    uint64_t square = 0;
    if (auto second = read(x)) {
      auto twice = *second - *intercept - 2 * delta[i];
      if (twice % 2)
        return {};
      square = static_cast<uint64_t>(std::bit_cast<int64_t>(twice) / 2);
    }
    sum(delta[i] - square, arg(i));
    sum(square, Array{"mul", arg(i), arg(i)});
    for (size_t j = 0; j < i; ++j) {
      auto y = origin;
      y[i] = 1;
      y[j] = 1;
      if (auto mixed = read(y))
        sum(*mixed - *intercept - delta[i] - delta[j], Array{"mul", arg(i), arg(j)});
    }
  }
  if (term.isNull())
    return Value(std::bit_cast<int64_t>(*intercept));
  if (*intercept)
    return Value(Array{"add", std::move(term), std::bit_cast<int64_t>(*intercept)});
  return term;
}
} // namespace

std::vector<Example> observe(const Function &fn) {
  scalarDomain(fn.sig);
  if (!fn.callees.empty() || fn.taskGroup)
    throw Error("unsupported", "inference requires a call-free expression");
  auto origin = zero(fn.sig);
  std::vector<Example> table;
  size_t steps = 500000;
  auto record = [&](const Array &args) {
    table.push_back({args, detail::evaluateGround(fn.body, args, {}, {}, steps)});
  };
  record(origin);
  for (size_t i = 0; i < origin.size(); ++i) {
    auto x = origin;
    x[i] = flip(x[i]);
    record(x);
    for (size_t j = 0; j < i; ++j) {
      auto y = x;
      y[j] = flip(y[j]);
      record(y);
    }
    if (fn.sig.parameters[i] == Type::I64)
      for (int64_t n : {2, -1, -3, 7}) {
        x[i] = n;
        record(x);
      }
  }
  return table;
}

std::vector<Value> models(const Signature &sig, const std::vector<Example> &samples) {
  scalarDomain(sig);
  if (samples.empty() || samples.size() > 128)
    throw Error("range", "inference expects 1..128 observations");
  std::vector<Value> fits;
  std::set<std::string> seen;
  size_t steps = 500000;
  auto candidate = [&](Value body) {
    if (fits.size() >= 16 || !seen.insert(encode(body)).second)
      return;
    auto post = checkPostcondition(Array{"eq", Array{"result"}, body}, sig);
    for (auto &item : samples)
      if (!detail::evaluateGround(post, item.args, item.expected, {}, steps).boolean())
        return;
    fits.push_back(std::move(body));
  };
  auto &first = samples.front();
  candidate(first.expected);
  if (auto polynomial = interpolate(sig, samples))
    candidate(*polynomial);
  for (size_t i = 0; i < sig.parameters.size(); ++i) {
    auto x = arg(i);
    auto &type = sig.parameters[i];
    if (type == sig.result)
      candidate(x);
    if (type == Type::Bool && sig.result == Type::Bool)
      candidate(Array{"not", x});
    if (type == Type::I64 && sig.result == Type::I64) {
      auto delta = static_cast<uint64_t>(first.expected.integer()) -
                   static_cast<uint64_t>(first.args[i].integer());
      candidate(Array{"add", x, std::bit_cast<int64_t>(delta)});
      candidate(Array{"if", Array{"lt", x, 0}, Array{"sub", 0, x}, x});
    }
    auto pair = [&](Value y) {
      if (sig.result == Type::Bool) {
        candidate(Array{"eq", x, y});
        candidate(Array{"ne", x, y});
        if (type == Type::Bool) {
          candidate(Array{"and", x, y});
          candidate(Array{"or", x, y});
        } else
          for (auto op : {"lt", "le", "gt", "ge"})
            candidate(Array{op, x, y});
      } else if (type == Type::I64) {
        for (auto op : {"add", "sub", "mul"})
          candidate(Array{op, x, y});
        for (auto op : {"lt", "gt"})
          candidate(Array{"if", Array{op, x, y}, x, y});
      }
    };
    for (size_t j = 0; j < sig.parameters.size(); ++j)
      if (sig.parameters[j] == type)
        pair(arg(j));
    if (type == Type::I64)
      for (int k : {0, 1, -1, 2})
        pair(k);
  }
  return fits;
}
} // namespace graphc::api::construction
