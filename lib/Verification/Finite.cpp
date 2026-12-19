#include "Finite.h"
#include "../Semantics/Sites.h"
#include "Sampling.h"
#include "graphc/Lowering/GuardCodes.h"
#include <algorithm>
#include <set>

namespace graphc::detail::finite {
void fields(const Value &request, std::initializer_list<std::string_view> allowed) {
  for (auto &[key, value] : request.object())
    if (std::ranges::find(allowed, key) == allowed.end())
      throw Error("field", "unexpected verification option: " + key);
}
size_t bound(const Value &args, std::string_view key, size_t fallback, size_t maximum) {
  if (auto *v = args.find(key)) {
    auto limit = v->unsignedInteger();
    if (!limit || limit > maximum)
      throw Error("limit",
                  "expected " + std::string(key) + " in 1.." + std::to_string(maximum));
    return limit;
  }
  return fallback;
}
Value normalize(const Type &type, const Value &value) {
  return type.expand(type.flatten(value));
}

namespace {
using Kind = Type::Kind;
[[noreturn]] void tooLarge() {
  throw Error("domain", "provide a bounded alphabet for a large or recursive event type");
}
// Cartesian product, formed only after checking its cardinality. A partial
// enumeration is never returned as the full domain.
void multiply(Array &partial, const Array &factor, size_t limit, std::string key = {}) {
  if (partial.empty() || factor.empty() || factor.size() > limit / partial.size())
    tooLarge();
  Array next;
  for (auto &row : partial)
    for (auto &item : factor) {
      auto combined = row;
      if (key.empty())
        std::get<Array>(combined.data).push_back(item);
      else
        std::get<Object>(combined.data).emplace(key, item);
      next.push_back(std::move(combined));
    }
  partial = std::move(next);
}
void discrete(const Type &type) {
  if (type.indirect())
    throw Error("unsupported", "finite analysis requires inline values");
  if (type.kind() == Kind::Float || type.kind() == Kind::Range)
    throw Error("unsupported", "finite analysis requires discrete values");
  if (!type.scalar() && type.kind() != Kind::Enum)
    for (size_t i = 0; i < type.length(); ++i)
      discrete(type.part(i));
}
void supported(const Expr &expr) {
  eachExpression(expr, [](const Expr &node) {
    discrete(node.type);
    if (node.memoryOperation() || node.op == Op::ProofIndex)
      throw Error("unsupported", "memory and proof indices require another model");
  });
}
} // namespace

Array enumerate(const Type &type, size_t limit) {
  if (!limit)
    tooLarge();
  Array rows;
  switch (type.kind()) {
  case Kind::Boolean:
    if (limit < 2)
      tooLarge();
    return {false, true};
  case Kind::Integer: {
    if (type.bits() > 16 || (size_t(1) << type.bits()) > limit)
      tooLarge();
    int64_t n = int64_t(1) << type.bits();
    for (int64_t i = 0; i < n; ++i)
      rows.emplace_back(type.isSigned() ? i - n / 2 : i);
    break;
  }
  case Kind::Enum:
    if (type.labels().size() > limit)
      tooLarge();
    for (auto &label : type.labels())
      rows.emplace_back(label);
    break;
  case Kind::Result:
    for (size_t i = 0; i < 2; ++i)
      for (auto &value : enumerate(type.part(i), limit - rows.size()))
        rows.emplace_back(Object{{type.labels()[i], value}});
    break;
  case Kind::Variant:
    for (size_t i = 0; i < type.labels().size(); ++i) {
      Array cases{Object{}};
      for (auto &field : type.caseFields(i)) {
        if (field.self())
          tooLarge();
        multiply(cases, enumerate(type.part(field.index), limit - rows.size()),
                 limit - rows.size(), field.label);
      }
      if (cases.size() > limit - rows.size())
        tooLarge();
      for (auto &data : cases)
        rows.emplace_back(Object{{type.labels()[i], std::move(data)}});
    }
    break;
  case Kind::Record:
    rows.emplace_back(Object{});
    for (size_t i = 0; i < type.length(); ++i)
      multiply(rows, enumerate(type.part(i), limit / rows.size()), limit, type.labels()[i]);
    break;
  case Kind::Array:
  case Kind::Vector: {
    Array current{Array{}};
    bool varying = type.kind() == Kind::Vector;
    if (varying)
      rows.emplace_back(Array{});
    for (size_t i = 0; i < type.length(); ++i) {
      auto left = limit - rows.size();
      multiply(current, enumerate(type.part(0), left / current.size()), left);
      if (varying)
        rows.insert(rows.end(), current.begin(), current.end());
    }
    if (!varying)
      rows = std::move(current);
    break;
  }
  default:
    tooLarge();
  }
  if (rows.empty() || rows.size() > limit)
    tooLarge();
  return rows;
}

Alphabet alphabet(const Type &type, const Value *events) {
  discrete(type);
  if (!events)
    return {enumerate(type, MaxEvents), true};
  if (events->array().empty() || events->array().size() > MaxEvents)
    throw Error("limit", "expected 1..256 distinct events");
  Array items;
  std::set<std::string> seen;
  for (auto &raw : events->array()) {
    auto item = normalize(type, raw);
    if (!seen.insert(encode(item)).second)
      throw Error("domain", "duplicate event");
    items.push_back(std::move(item));
  }
  bool complete = false;
  try {
    complete = enumerate(type, MaxEvents).size() == items.size();
  } catch (const Error &e) {
    if (e.code != "domain")
      throw;
  }
  return {std::move(items), complete};
}
Expr predicate(const Value &source, const Signature &sig, bool result,
               std::string_view field) {
  auto expr = checkPredicate(source, sig, result, field);
  supported(expr);
  return expr;
}
std::string guard(const Error &e) {
  if (e.code == "predicate_limit")
    throw Error("budget", "model evaluation budget reached");
  if (e.code.starts_with("predicate_")) {
    auto reason = e.code.substr(10);
    if (guardCode(reason))
      return reason;
  }
  throw e;
}
Value Budget::eval(const Expr &expr, const Array &args, const Value &result) {
  return evaluateGround(expr, args, result, {}, remaining);
}
bool Budget::holds(const Expr &expr, const Array &args, const Value &result) {
  return eval(expr, args, result).boolean();
}
Machine::Machine(Context &ctx, NodeID root) : id(root), code(closedProgram(ctx, root)) {
  for (auto &[key, fn] : code.functions) {
    for (auto &type : fn.sig.parameters)
      discrete(type);
    supported(fn.body);
  }
}
Value Machine::run(Budget &budget, const Array &args) const {
  auto &fn = code.functions.at(id);
  if (args.size() != fn.sig.parameters.size())
    throw Error("type", "wrong transition arity", id.str());
  for (size_t i = 0; i < args.size(); ++i)
    fn.sig.parameters[i].validate(args[i]);
  auto result = evaluateGround(fn.body, args, {}, code.functions, budget.remaining);
  return normalize(fn.sig.result, result);
}
} // namespace graphc::detail::finite
