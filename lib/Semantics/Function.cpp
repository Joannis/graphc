#include "graphc/Semantics/Function.h"
#include <algorithm>
#include <array>

namespace graphc {
namespace {
constexpr std::array<std::string_view, 30> Ops{
    "integer", "boolean", "arg",     "result", "add",    "sub", "mul",   "div",
    "rem",     "eq",      "ne",      "lt",     "le",     "gt",  "ge",    "and",
    "or",      "not",     "if",      "call",   "assert", "let", "local", "fold",
    "bit_and", "bit_or",  "bit_xor", "shl",    "lshr",   "ashr"};
static_assert(Ops.size() == static_cast<size_t>(Op::AShr) + 1);

Op parseOp(std::string_view op) {
  auto it = std::find(Ops.begin(), Ops.end(), op);
  if (it == Ops.end())
    throw Error("operation", "unknown operation '" + std::string(op) + "'");
  return static_cast<Op>(it - Ops.begin());
}

void collect(const Value &value, std::set<NodeID> &calls, size_t depth) {
  if (depth > MaxExpressionDepth)
    throw Error("limit", "expression nesting exceeds 48");
  auto *args = std::get_if<Array>(&value.data);
  if (!args)
    return;
  // An argument index and a callee UUID are part of the opcode. Only
  // operand expressions contribute to nesting, exactly as in the checker.
  size_t first = 1;
  if (args->size() >= 2) {
    const auto &op = args->front().string();
    if (op == "call")
      calls.insert(NodeID::parse((*args)[1].string()));
    if (op == "arg" || op == "call" || op == "local" || op == "fold")
      first = 2;
  }
  for (size_t i = first; i < args->size(); ++i)
    collect((*args)[i], calls, depth + 1);
}
} // namespace

std::string_view name(Op op) {
  auto index = static_cast<size_t>(op);
  if (index >= Ops.size())
    throw Error("operation", "invalid op");
  return Ops[index];
}
std::string_view name(Type type) {
  if (type == Type::I64)
    return "i64";
  if (type == Type::Bool)
    return "bool";
  throw Error("type", "invalid type");
}
Type type(std::string_view s) {
  if (s == "i64")
    return Type::I64;
  if (s == "bool")
    return Type::Bool;
  throw Error("type", "unsupported type '" + std::string(s) + "'");
}
Type scalarType(const Value &value) {
  if (std::holds_alternative<bool>(value.data))
    return Type::Bool;
  if (std::holds_alternative<int64_t>(value.data))
    return Type::I64;
  throw Error("type", "expected i64 or bool");
}
Value Signature::value() const {
  Array params;
  for (auto param : parameters)
    params.emplace_back(name(param));
  return Object{{"params", std::move(params)}, {"result", name(result)}};
}
Signature Signature::parse(const Value &v) {
  if (v.object().size() != 2 || v.at("params").array().size() > MaxParameters)
    throw Error("signature", "expected params (up to 8) and result");
  Signature sig{{}, type(v.at("result").string())};
  for (const auto &p : v.at("params").array())
    sig.parameters.push_back(type(p.string()));
  return sig;
}
void Signature::validate(const Array &arguments) const {
  if (arguments.size() != parameters.size())
    throw Error("arity", "wrong number of arguments");
  for (size_t i = 0; i < arguments.size(); ++i)
    if (scalarType(arguments[i]) != parameters[i])
      throw Error("type", "argument " + std::to_string(i) + " should be " +
                              std::string(name(parameters[i])));
}

Value Expr::pack() const {
  Array out{name(op), name(type)};
  if (op == Op::Call)
    out.emplace_back(target.str());
  else
    out.emplace_back(number);
  for (const auto &arg : inputs)
    out.push_back(arg.pack());
  return out;
}
Expr Expr::unpack(const Value &value) {
  const auto &v = value.array();
  if (v.size() < 3)
    throw Error("encoding", "invalid typed expression");
  Expr expr{parseOp(v[0].string()), graphc::type(v[1].string())};
  if (expr.op == Op::Call)
    expr.target = NodeID::parse(v[2].string());
  else
    expr.number = v[2].integer();
  for (size_t i = 3; i < v.size(); ++i)
    expr.inputs.push_back(unpack(v[i]));
  return expr;
}
std::string Function::serialize() const {
  Object calls;
  for (const auto &[callee, signature] : callees)
    calls.emplace(callee.str(), signature.value());
  return encode(Object{{"id", id.str()},
                       {"signature", sig.value()},
                       {"body", body.pack()},
                       {"calls", std::move(calls)}});
}
Function Function::deserialize(std::string_view bytes) {
  auto value = decode(bytes);
  Function function{NodeID::parse(value.at("id").string()),
                    Signature::parse(value.at("signature")),
                    Expr::unpack(value.at("body")),
                    {}};
  for (const auto &[id, sig] : value.at("calls").object())
    function.callees.emplace(NodeID::parse(id), Signature::parse(sig));
  return function;
}

Node functionNode(NodeID id, Value payload, Value metadata) {
  std::set<NodeID> calls;
  try {
    collect(payload.at("body"), calls, 0);
  } catch (const Error &e) {
    throw Error(e.code, e.what(), id.str());
  }
  std::vector<Dependency> edges;
  for (auto callee : calls)
    edges.push_back({callee, DependencyKind::Implementation});
  return Node(id, NodeKind::Function, std::move(payload), std::move(edges),
              std::move(metadata));
}
Node makeFunction(NodeID id, const Signature &sig, Value body, Value metadata) {
  return functionNode(
      id, Object{{"interface", sig.value()}, {"effects", Array{}}, {"body", std::move(body)}},
      std::move(metadata));
}
} // namespace graphc
