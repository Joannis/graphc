#include "graphc/Semantics/Function.h"
#include <algorithm>
#include <array>

namespace graphc {
namespace {
constexpr std::array<std::string_view, 45> Ops{
    "integer",      "boolean",      "arg",     "result",  "add",    "sub",     "mul",
    "div",          "rem",          "eq",      "ne",      "lt",     "le",      "gt",
    "ge",           "and",          "or",      "not",     "if",     "call",    "assert",
    "let",          "local",        "fold",    "bit_and", "bit_or", "bit_xor", "shl",
    "lshr",         "ashr",         "literal", "array",   "record", "at",      "put",
    "length",       "field",        "with",    "ok",      "error",  "is_ok",   "unwrap",
    "unwrap_error", "input_length", "byte"};
static_assert(Ops.size() == static_cast<size_t>(Op::Byte) + 1);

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
    if (op == "literal")
      return;
    if (op == "record") {
      for (const auto &[field, expr] : (*args)[1].object())
        collect(expr, calls, depth + 1);
      return;
    }
    if (op == "call")
      calls.insert(NodeID::parse((*args)[1].string()));
    if (op == "arg" || op == "call" || op == "local" || op == "fold" || op == "ok" ||
        op == "error")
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
Effects Effects::parse(const Value &v) {
  const auto &effects = v.array();
  if (effects.empty())
    return {};
  if (effects.size() == 1 && effects.front().string() == "input")
    return {true};
  throw Error("effects", "expected [] or [\"input\"]");
}
Value Effects::value() const { return input ? Array{"input"} : Array{}; }

Object Signature::description() const {
  return {{"interface", value()}, {"effects", effects.value()}};
}
Signature Signature::fromPayload(const Value &v) {
  auto sig = parse(v.at("interface"));
  sig.effects = Effects::parse(v.at("effects"));
  return sig;
}
Value Signature::value() const {
  Array params;
  for (const auto &param : parameters)
    params.emplace_back(param.value());
  return Object{{"params", std::move(params)}, {"result", result.value()}};
}
Signature Signature::parse(const Value &v) {
  if (v.object().size() != 2 || v.at("params").array().size() > MaxParameters)
    throw Error("signature", "expected params (up to 8) and result");
  Signature sig{{}, Type::parse(v.at("result"))};
  for (const auto &p : v.at("params").array())
    sig.parameters.push_back(Type::parse(p));
  if (sig.inputWidth() > MaxSlots)
    throw Error("signature", "parameter list exceeds 64 scalar slots");
  return sig;
}
void Signature::validate(const Array &arguments) const {
  if (arguments.size() != parameters.size())
    throw Error("arity", "wrong number of arguments");
  for (size_t i = 0; i < arguments.size(); ++i) {
    try {
      parameters[i].validate(arguments[i]);
    } catch (const Error &e) {
      throw Error("type", "argument " + std::to_string(i) + ": " + e.what());
    }
  }
}
bool Signature::framed() const {
  return effects.input || !result.scalar() ||
         std::any_of(parameters.begin(), parameters.end(),
                     [](const Type &t) { return !t.scalar(); });
}
size_t Signature::inputWidth() const {
  size_t width = 0;
  for (const auto &type : parameters)
    width += type.width();
  return width;
}
std::vector<int64_t> Signature::flatten(const Array &arguments) const {
  if (arguments.size() != parameters.size())
    throw Error("arity", "wrong number of arguments");
  std::vector<int64_t> flat;
  flat.reserve(inputWidth());
  for (size_t i = 0; i < arguments.size(); ++i) {
    auto part = parameters[i].flatten(arguments[i]);
    flat.insert(flat.end(), part.begin(), part.end());
  }
  return flat;
}

Value Expr::pack() const {
  Array out{name(op), type.value()};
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
  Expr expr{parseOp(v[0].string()), Type::parse(v[1])};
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
    calls.emplace(callee.str(), signature.description());
  return encode(Object{{"id", id.str()},
                       {"signature", sig.description()},
                       {"body", body.pack()},
                       {"calls", std::move(calls)}});
}
Function Function::deserialize(std::string_view bytes) {
  auto value = decode(bytes);
  Function function{NodeID::parse(value.at("id").string()),
                    Signature::fromPayload(value.at("signature")),
                    Expr::unpack(value.at("body")),
                    {}};
  for (const auto &[id, sig] : value.at("calls").object())
    function.callees.emplace(NodeID::parse(id), Signature::fromPayload(sig));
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
  auto fields = sig.description();
  fields["body"] = std::move(body);
  return functionNode(id, std::move(fields), std::move(metadata));
}
} // namespace graphc
