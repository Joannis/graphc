#include "Differentiation.h"
#include <algorithm>
#include <set>

namespace graphc::detail {
namespace {
using Kind = Type::Kind;
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("differentiation", std::move(message));
}
bool active(const Type &t) { return t.kind() == Kind::Float; }
Type dual(const Type &t) {
  if (active(t))
    return Type::record({{"primal", t}, {"tangent", t}});
  if (t.scalar())
    return t;
  if (t.kind() == Kind::Array)
    return Type::array(dual(t.part(0)), t.length());
  if (t.kind() == Kind::Record && !t.boxed()) {
    std::map<std::string, Type> members;
    for (size_t i = 0; i < t.length(); ++i)
      members.emplace(t.labels()[i], dual(t.part(i)));
    return Type::record(std::move(members));
  }
  throw Error("differentiation", "expected scalar, fixed array or inline record");
}
Value pair(Value primal, Value tangent) {
  return Array{"record",
               Object{{"primal", std::move(primal)}, {"tangent", std::move(tangent)}}};
}
Value field(Value v, std::string_view key) { return Array{"field", std::move(v), key}; }
Value local(size_t index) { return Array{"local", index}; }
Value number(const Type &t, double v) { return Array{"literal", t.value(), v}; }

// The same traversal seeds literal aggregates and the basis vectors of a
// gradient. Integer and Boolean values are passive coordinates.
Value lift(const Type &t, Value value, size_t &next, std::optional<size_t> seed) {
  if (active(t))
    return pair(std::move(value), number(t, seed == next++ ? 1.0 : 0.0));
  if (t.scalar())
    return value;
  if (t.kind() == Kind::Array) {
    Array result{"array"};
    for (size_t i = 0; i < t.length(); ++i)
      result.push_back(lift(t.part(0), Array{"at", value, i}, next, seed));
    return result;
  }
  require(t.kind() == Kind::Record && !t.boxed(), "unsupported aggregate tangent");
  Object result;
  for (size_t i = 0; i < t.length(); ++i) {
    auto &key = t.labels()[i];
    result.emplace(key, lift(t.part(i), field(value, key), next, seed));
  }
  return Array{"record", std::move(result)};
}

struct Transform {
  std::map<NodeID, NodeID> &helpers;
  std::vector<size_t> slots;
  size_t depth = 0;
  // Do not duplicate child trees. The two operands and the primal result
  // are evaluated before the tangent, left to right, exactly once.
  Value binary(const Expr &e) {
    auto lhs = lower(e.inputs[0]);
    ++depth;
    auto rhs = lower(e.inputs[1]);
    --depth;
    Value p = Array{name(e.op), field(local(1), "primal"), field(local(0), "primal")};
    auto x = field(local(2), "primal"), dx = field(local(2), "tangent");
    auto y = field(local(1), "primal"), dy = field(local(1), "tangent");
    Value d;
    if (e.op == Op::Mul)
      d = Array{"add", Array{"mul", dx, y}, Array{"mul", x, dy}};
    else if (e.op == Op::Div)
      d = Array{"div", Array{"sub", dx, Array{"mul", local(0), dy}}, y};
    else
      d = Array{name(e.op), dx, dy};
    return Array{"let", std::move(lhs),
                 Array{"let", std::move(rhs),
                       Array{"let", std::move(p), pair(local(0), std::move(d))}}};
  }
  Value lower(const Expr &e) {
    auto child = [&](size_t i) { return lower(e.inputs.at(i)); };
    auto args = [&](Array prefix) -> Value {
      for (auto &operand : e.inputs)
        prefix.push_back(lower(operand));
      return prefix;
    };
    switch (e.op) {
    case Op::Integer:
      return e.number;
    case Op::Boolean:
      return bool(e.number);
    case Op::Argument:
      return Array{"arg", e.number};
    case Op::Local:
      return local(depth - 1 - slots.at(slots.size() - 1 - e.number));
    case Op::Literal:
    case Op::Constant: {
      std::vector<int64_t> bits;
      for (auto &lane : e.inputs)
        bits.push_back(lane.number);
      Value literal = Array{"literal", e.type.value(), e.type.expand(bits)};
      if (dual(e.type) == e.type)
        return literal;
      size_t next = 0;
      if (e.type.scalar())
        return lift(e.type, std::move(literal), next, {});
      return Array{"let", std::move(literal), lift(e.type, local(0), next, {})};
    }
    case Op::Let:
    case Op::Fold: {
      bool loop = e.op == Op::Fold;
      Array result{name(e.op)};
      if (loop)
        result.emplace_back(e.number);
      unsigned n = loop ? 2 : 1;
      for (unsigned i = 0; i < n; ++i)
        result.push_back(child(i));
      for (unsigned i = 0; i < n; ++i)
        slots.push_back(depth++);
      result.push_back(child(n));
      slots.resize(slots.size() - n);
      depth -= n;
      return result;
    }
    case Op::Add:
    case Op::Sub:
    case Op::Mul:
    case Op::Div:
      return active(e.type) ? binary(e) : args({name(e.op)});
    case Op::Eq:
    case Op::Ne:
    case Op::Lt:
    case Op::Le:
    case Op::Gt:
    case Op::Ge: {
      auto &type = e.inputs[0].type;
      if (active(type))
        return Array{name(e.op), field(child(0), "primal"), field(child(1), "primal")};
      require(dual(type) == type, "aggregate comparison of active values is unsupported");
      return args({name(e.op)});
    }
    case Op::Cast: {
      auto target = e.type.value();
      if (active(e.inputs[0].type)) {
        require(active(e.type), "float to integer conversion is discontinuous");
        return Array{"let", child(0),
                     pair(Array{"cast", target, field(local(0), "primal")},
                          Array{"cast", target, field(local(0), "tangent")})};
      }
      Value value = Array{"cast", target, child(0)};
      return active(e.type) ? pair(std::move(value), number(e.type, 0.0)) : value;
    }
    case Op::Call:
      return args({"call", helpers.at(e.target).str()});
    case Op::Record: {
      Object members;
      for (size_t i = 0; i < e.inputs.size(); ++i)
        members.emplace(e.type.labels()[i], child(i));
      return Array{"record", std::move(members)};
    }
    case Op::Field:
      return field(child(0), e.inputs[0].type.labels().at(e.number));
    case Op::With:
      return Array{"with", child(0), e.type.labels().at(e.number), child(1)};
    case Op::Array:
    case Op::Length:
    case Op::At:
    case Op::Put:
    case Op::If:
    case Op::Assert:
    case Op::And:
    case Op::Or:
    case Op::Not:
    case Op::BitAnd:
    case Op::BitOr:
    case Op::BitXor:
    case Op::Shl:
    case Op::LShr:
    case Op::AShr:
    case Op::Rem:
      return args({name(e.op)});
    default:
      throw Error("differentiation", "unsupported operation " + std::string(name(e.op)));
    }
  }
};

// Generate one forward sweep per real coordinate, preserving the input
// shape for the resulting partials. Do not silently drop passive arguments
// from the public calling convention.
size_t coordinates(const Type &t) {
  if (t.scalar())
    return active(t);
  size_t count = 0;
  for (size_t i = 0; i < t.length(); ++i)
    count += coordinates(t.part(i));
  return count;
}

struct Gradient {
  const Signature &sig;
  NodeID target;
  size_t next = 0;
  Value sweep(size_t seed) const {
    Array call{"call", target.str()};
    size_t cursor = 0;
    for (size_t i = 0; i < sig.parameters.size(); ++i)
      call.push_back(lift(sig.parameters[i], Array{"arg", i}, cursor, seed));
    return call;
  }
  std::pair<Type, Value> partials(const Type &t) {
    if (active(t)) {
      size_t coordinate = next++;
      return {sig.result, field(coordinate ? sweep(coordinate) : local(0), "tangent")};
    }
    if (t.kind() == Kind::Array) {
      Array result{"array"};
      Type element;
      for (size_t i = 0; i < t.length(); ++i) {
        auto [type, expression] = partials(t.part(i));
        element = type;
        result.push_back(std::move(expression));
      }
      return {Type::array(element, t.length()), std::move(result)};
    }
    std::map<std::string, Type> members;
    Object values;
    for (size_t i = 0; i < t.length(); ++i)
      if (coordinates(t.part(i))) {
        auto [type, expression] = partials(t.part(i));
        members.emplace(t.labels()[i], type);
        values.emplace(t.labels()[i], std::move(expression));
      }
    return {Type::record(std::move(members)), Array{"record", std::move(values)}};
  }
  std::pair<Type, Value> wrapper(const Value &request) {
    require(active(sig.result), "gradient and partial require a scalar floating result");
    size_t count = 0;
    for (auto &t : sig.parameters)
      count += coordinates(t);
    require(count > 0, "expected at least one floating input coordinate");
    if (auto *coordinate = request.find("coordinate")) {
      auto index = coordinate->unsignedInteger();
      require(index < count, "partial coordinate is outside the input shape");
      return {sig.result, field(sweep(index), "tangent")};
    }
    require(count <= 32, "gradient exceeds 32 coordinates, request one partial or jvp");
    std::map<std::string, Type> members{{"value", sig.result}};
    Object values{{"value", field(local(0), "primal")}};
    for (size_t i = 0; i < sig.parameters.size(); ++i)
      if (coordinates(sig.parameters[i])) {
        auto [type, expression] = partials(sig.parameters[i]);
        auto name = "d" + std::to_string(i);
        members.emplace(name, type);
        values.emplace(name, std::move(expression));
      }
    return {Type::record(std::move(members)),
            Array{"let", sweep(0), Array{"record", std::move(values)}}};
  }
};

struct Builder {
  Context &ctx;
  std::set<NodeID> visiting{};
  std::map<NodeID, NodeID> helpers{};
  Object sources{};
  Array generated{};
  size_t budget = 512 * 1024;
  NodeID emit(NodeID source, const Signature &sig, Value body, const Value &request) {
    auto payload = sig.description();
    payload["body"] = std::move(body);
    auto bytes = encode(payload);
    if (bytes.size() > budget)
      throw Error("limit", "differentiation exceeds 512 KiB of generated graph");
    budget -= bytes.size();
    auto key =
        hash("derivative/1", encode(Array{source.str(), request, hash("body", bytes).hex()}));
    auto id = NodeID::named("derivative/" + key.hex());
    generated.emplace_back(Object{{"id", id.str()}, {"payload", std::move(payload)}});
    return id;
  }
  Signature visit(NodeID id) try {
    require(visiting.insert(id).second,
            "recursive differentiation requires explicit unrolling");
    require(visiting.size() + helpers.size() <= 64, "differentiation exceeds 64 functions");
    auto fn = Function::deserialize(ctx.query("type_check", id));
    require(fn.sig.effects == Effects{} && fn.sig.capabilities.empty() && !fn.taskGroup,
            "differentiate pure functions without host calls or task groups");
    std::vector<Type> parameters;
    for (auto &param : fn.sig.parameters)
      parameters.push_back(dual(param));
    auto result = dual(fn.sig.result);
    for (auto &[callee, _] : fn.callees)
      if (!helpers.contains(callee))
        visit(callee);
    auto body = Transform{helpers, {}}.lower(fn.body);
    auto helper = emit(id, Signature(std::move(parameters), result), std::move(body),
                       Object{{"mode", "jvp"}});
    sources.emplace(
        id.str(), Object{{"revision", ctx.read(id).revision.hex()}, {"dual", helper.str()}});
    helpers.emplace(id, helper);
    visiting.erase(id);
    return fn.sig;
  } catch (const Error &e) {
    throw e.atNode(id.str());
  }
};

std::string derive(Context &ctx, NodeID id, const Value &args) {
  auto request = differentiationRequest(args);
  Builder builder{ctx};
  auto sig = builder.visit(id);
  require(coordinates(sig.result) &&
              std::ranges::any_of(sig.parameters,
                                  [](auto &type) { return coordinates(type) != 0; }),
          "differentiation needs a floating input and output");
  auto entry = builder.helpers.at(id);
  if (request.at("mode") != "jvp") {
    auto [type, body] = Gradient{sig, entry}.wrapper(request);
    entry = builder.emit(id, Signature(sig.parameters, type), std::move(body), request);
  }
  return encode(Object{{"entry", entry.str()},
                       {"sources", std::move(builder.sources)},
                       {"functions", std::move(builder.generated)}});
}
std::string reverse(Context &ctx, NodeID id, const Value &args) {
  auto request = differentiationRequest(args);
  require(differentiationQuery(request) == "reverse_ad", "expected reverse or vjp mode");
  Builder builder{ctx};
  auto plan = reversePlan(ctx, id, request.at("mode") == "vjp");
  auto entry = builder.emit(id, plan.sig, std::move(plan.body), request);
  return encode(Object{{"entry", entry.str()},
                       {"sources", std::move(plan.sources)},
                       {"tape", std::move(plan.tape)},
                       {"functions", std::move(builder.generated)}});
}
std::string validate(Context &ctx, NodeID id, const Value &) {
  auto node = ctx.read(id);
  auto &data = node.payload;
  require(node.kind == NodeKind::Environment && data.at("format") == library::Derivative,
          "expected derivative provenance");
  auto source = NodeID::parse(data.at("source").string());
  auto &request = data.at("request");
  auto result =
      ctx.query(differentiationQuery(request), source, derivationParameters(request));
  auto nodes = derivatives(source, request, result);
  require(nodes.back().id == id && nodes.back().revision == node.revision,
          "source or differentiation parameters changed, regenerate the derivative");
  nodes.pop_back();
  for (auto &expected : nodes) {
    require(ctx.read(expected.id).revision == expected.revision,
            "edited function does not match the derived graph");
    (void)ctx.query("type_check", expected.id);
  }
  return encode(Object{{"derivation", hash("blob", result).hex()}, {"status", "checked"}});
}
} // namespace

std::string_view differentiationQuery(const Value &request) {
  auto &mode = request.at("mode");
  return mode == "reverse" || mode == "vjp" ? "reverse_ad" : "forward_ad";
}

Value derivationParameters(const Value &request) {
  auto fields = request.object();
  fields.erase("stable");
  return fields;
}

Value differentiationRequest(const Value &args) {
  auto fields = args.object();
  bool stable = false;
  if (auto *option = args.find("stable")) {
    stable = option->boolean();
    fields.erase("stable");
  }
  if (fields.empty())
    fields.emplace("mode", "gradient");
  Value request = std::move(fields);
  auto &mode = request.at("mode");
  if (mode == "partial") {
    require(request.object().size() == 2, "partial takes a coordinate");
    request.at("coordinate").unsignedInteger();
  } else
    require(request.object().size() == 1 &&
                (mode == "jvp" || mode == "gradient" || mode == "vjp" || mode == "reverse"),
            "expected mode gradient, partial, jvp, reverse or vjp");
  if (stable)
    std::get<Object>(request.data).emplace("stable", true);
  return request;
}

std::vector<Node> derivatives(NodeID source, const Value &request,
                              const std::string &artifact) {
  auto plan = decode(artifact);
  std::vector<Node> nodes;
  auto entry = NodeID::parse(plan.at("entry").string());
  auto published = entry;
  if (request.find("stable")) {
    auto key = hash("derivative/stable/1",
                    encode(Array{source.str(), derivationParameters(request)}));
    published = NodeID::named("derivative/stable/" + key.hex());
  }
  // The root is last in the acyclic emission order. Only it can use a
  // stable identity. Helpers may be shared by independent derivations.
  for (auto &fn : plan.at("functions").array()) {
    auto fnID = NodeID::parse(fn.at("id").string());
    nodes.push_back(functionNode(fnID == entry ? published : fnID, fn.at("payload")));
  }
  require(!nodes.empty() && nodes.back().id == published, "missing derivative entry");
  auto id = NodeID::named("derivative/origin/" + published.str());
  nodes.push_back(library::record(id, Object{{"format", library::Derivative},
                                             {"entry", published.str()},
                                             {"source", source.str()},
                                             {"request", request},
                                             {"artifact", hash("blob", artifact).hex()}}));
  return nodes;
}

void registerDifferentiation(Engine &engine) {
  engine.define("forward_ad", GRAPHC_AD_VERSION, {}, derive);
  engine.define("reverse_ad", GRAPHC_REVERSE_AD_VERSION, {}, reverse);
  engine.define("check_derivative", GRAPHC_AD_VERSION, {}, validate);
}
} // namespace graphc::detail
