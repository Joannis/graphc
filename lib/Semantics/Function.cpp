#include "graphc/Semantics/Function.h"
#include "Body.h"
#include "TypeReferences.h"
#include "graphc/Semantics/Flow.h"
#include "graphc/Semantics/Storage.h"
#include "graphc/Semantics/Tasks.h"
#include <algorithm>
#include <array>
#include <set>

namespace graphc {
namespace {
constexpr auto Ops = std::to_array<std::string_view>(
    {"integer",     "boolean",     "arg",          "result",
     "add",         "sub",         "mul",          "div",
     "rem",         "eq",          "ne",           "lt",
     "le",          "gt",          "ge",           "and",
     "or",          "not",         "if",           "call",
     "assert",      "let",         "local",        "fold",
     "bit_and",     "bit_or",      "bit_xor",      "shl",
     "lshr",        "ashr",        "literal",      "array",
     "record",      "at",          "put",          "length",
     "field",       "with",        "ok",           "error",
     "is_ok",       "unwrap",      "unwrap_error", "input_length",
     "byte",        "emit",        "emit_text",    "output_length",
     "output_byte", "const",       "proof_index",  "vector",
     "string",      "capacity",    "append",       "concat",
     "slice",       "cast",        "external",     "variant",
     "case_index",  "is_case",     "case_field",   "node_count",
     "alloc",       "try_alloc",   "move",         "drop",
     "borrow",      "mut",         "input_view",   "range",
     "each",        "push",        "try_push",     "extend",
     "try_extend",  "reserve",     "try_reserve",  "insert",
     "try_insert",  "remove",      "contains",     "get",
     "get_or",      "sort",        "sort_by",      "clear",
     "emit_bytes",  "put_field",   "utf8",         "memory_limit",
     "memory_used", "memory_peak", "text_literal", "bytes_literal",
     "base64_encode", "base64_decode", "base64_decode_into"});
static_assert(Ops.size() == static_cast<size_t>(Op::Base64DecodeInto) + 1);

Op parseOp(std::string_view op) {
  auto it = std::find(Ops.begin(), Ops.end(), op);
  if (it == Ops.end())
    throw Error("operation", "unknown operation '" + std::string(op) + "'");
  return static_cast<Op>(it - Ops.begin());
}

void addLayout(const Value &target, std::vector<Dependency> &edges) {
  edges.push_back({NodeID::parse(target.string()), DependencyKind::Layout});
}

void collect(const Value &root, const Value &value, std::vector<Dependency> &edges,
             size_t depth) try {
  if (depth > MaxExpressionDepth)
    throw Error("limit", "expression nesting exceeds 48");
  auto *args = std::get_if<Array>(&value.data);
  if (!args)
    return;
  if (args->size() >= 2) {
    auto &op = args->front().string();
    if (op == "call" || op == "const")
      edges.push_back(
          {NodeID::parse((*args)[1].string()),
           op == "call" ? DependencyKind::Implementation : DependencyKind::Resource});
  }
  detail::eachConstructorReference(value, [&](const Value &ref) { addLayout(ref, edges); });
  detail::eachOperand(value, [&](const Value &child, size_t, std::string_view) {
    collect(root, child, edges, depth + 1);
  });
} catch (const Error &e) {
  if (e.location)
    throw;
  throw detail::located(e, "body", root, value);
}

// Find a path only on the error path. Comparing references distinguishes
// repeated equal expressions. No pointer becomes part of a persistent key.
bool locate(const Value &source, const Value &target, std::string &path, size_t depth) {
  if (&source == &target)
    return true;
  if (depth > 2 * MaxExpressionDepth + 2)
    return false;
  if (const auto *array = std::get_if<Array>(&source.data)) {
    for (size_t i = 0; i < array->size(); ++i)
      if (locate((*array)[i], target, path, depth + 1)) {
        path = "/" + std::to_string(i) + path;
        return true;
      }
  } else if (const auto *fields = std::get_if<Object>(&source.data)) {
    for (const auto &[key, child] : *fields)
      if (locate(child, target, path, depth + 1)) {
        std::string escaped;
        for (auto c : key)
          if (c == '~')
            escaped += "~0";
          else if (c == '/')
            escaped += "~1";
          else
            escaped += c;
        path = "/" + escaped + path;
        return true;
      }
  }
  return false;
}
} // namespace

Error detail::located(const Error &error, std::string_view field, const Value &root,
                      const Value &site) {
  auto result = error;
  if (!result.location)
    result.location = location(field, root, site);
  return result;
}

std::optional<DiagnosticLocation> detail::location(std::string_view field, const Value &root,
                                                   const Value &site) {
  std::string path, op = "invalid";
  if (!locate(root, site, path, 0))
    return std::nullopt;
  if (auto *args = std::get_if<Array>(&site.data); args && !args->empty()) {
    if (auto *s = std::get_if<std::string>(&args->front().data); s && s->size() <= 64)
      op = *s;
  } else if (std::holds_alternative<int64_t>(site.data))
    op = "integer";
  else if (std::holds_alternative<bool>(site.data))
    op = "boolean";
  else if (std::holds_alternative<uint64_t>(site.data) ||
           std::holds_alternative<double>(site.data))
    op = "literal";
  return DiagnosticLocation{std::string(field), std::move(path), std::move(op)};
}

std::string_view name(Op op) {
  auto index = static_cast<size_t>(op);
  if (index >= Ops.size())
    throw Error("operation", "invalid op");
  return Ops[index];
}
Effects Effects::parse(const Value &v) {
  const auto &effects = v.array();
  Effects result;
  for (const auto &item : effects) {
    auto &key = item.string();
    result.input |= key == "input";
    result.memory |= key == "memory";
    result.output |= key == "output";
  }
  if (result.value() != v)
    throw Error("effects", "expected a sorted subset of [\"input\", \"memory\", \"output\"]");
  return result;
}
Value Effects::value() const {
  Array names;
  if (input)
    names.emplace_back("input");
  if (memory)
    names.emplace_back("memory");
  if (output)
    names.emplace_back("output");
  return names;
}

bool TypeDefinition::reserved(const Value &payload) {
  auto *format = payload.find("format");
  auto *text = format ? std::get_if<std::string>(&format->data) : nullptr;
  return text && text->starts_with("graphc.type/");
}

bool TypeDefinition::accepts(const Node &node) {
  return node.kind == NodeKind::Type && reserved(node.payload);
}

namespace {
std::vector<Dependency> layoutEdges(const Value &descriptor) {
  std::set<Dependency> edges;
  detail::eachTypeReference(descriptor, [&](const Value &ref) {
    edges.insert({NodeID::parse(ref.string()), DependencyKind::Layout});
  });
  return {edges.begin(), edges.end()};
}

bool compositeLayout(const Value &payload) {
  if (payload.object().size() != 2 || !TypeDefinition::reserved(payload))
    throw Error("type", "expected a type format and layout");
  const auto &layout = payload.at("layout");
  const auto &format = payload.at("format").string();
  if (format == TypeDefinition::Format)
    return false;
  if (format != TypeDefinition::Composite || layout.find("ref") ||
      layoutEdges(layout).empty())
    throw Error("type", "expected graphc.type/1 or graphc.type/2 with nested references");
  return true;
}
} // namespace

Type TypeDefinition::parse(const Value &payload, const Type::Resolver &resolve) {
  if (!compositeLayout(payload))
    return Type::parse(payload.at("layout"));
  return Type::parse(payload.at("layout"), resolve);
}

Type TypeDefinition::read(SemanticRead node, const Type::Resolver &resolve) {
  if (node.kind != NodeKind::Type)
    throw Error("type", "expected a type definition");
  if (node.dependencies != layoutEdges(node.payload.at("layout")))
    throw Error("type", "declared edges do not match type references");
  return parse(node.payload, resolve);
}

Node typeNode(NodeID id, Value payload, Value metadata) try {
  // Check syntax and lower bounds on size before the whole batch is
  // available. Only resolution against the final snapshot checks the layout.
  const auto &layout = payload.at("layout");
  if (compositeLayout(payload))
    detail::checkLayoutSyntax(layout);
  else
    (void)Type::parse(layout);
  auto edges = layoutEdges(layout);
  return Node(id, NodeKind::Type, std::move(payload), std::move(edges), std::move(metadata));
} catch (const Error &e) {
  throw e.atNode(id.str());
}

Node makeType(NodeID id, const Type &type, Value metadata) {
  return Node(id, NodeKind::Type,
              Object{{"format", TypeDefinition::Format}, {"layout", type.value()}}, {},
              std::move(metadata));
}

Value typeRef(NodeID id) { return Object{{"ref", id.str()}}; }

bool Constant::reserved(const Value &payload) {
  auto *format = payload.find("format");
  auto *s = format ? std::get_if<std::string>(&format->data) : nullptr;
  return s && s->starts_with("graphc.constant/");
}

bool Constant::accepts(const Node &node) {
  return node.kind == NodeKind::Constant && reserved(node.payload);
}

namespace {
Type constantType(const Value &payload, const Type::Resolver &resolve) {
  if (payload.object().size() != 2 || !Constant::reserved(payload))
    throw Error("constant", "expected a constant format and resources");
  const auto &data = payload.at("resources");
  if (data.object().size() != 2 || !data.find("value"))
    throw Error("constant", "expected type and value");
  const auto &descriptor = data.at("type");
  const auto &format = payload.at("format").string();
  if (format == Constant::Format)
    return Type::parse(descriptor);
  if (format != Constant::Linked || layoutEdges(descriptor).empty())
    throw Error("constant",
                "expected graphc.constant/1 or graphc.constant/2 with references");
  return Type::parse(descriptor, resolve);
}
} // namespace

Constant Constant::parse(const Value &payload, const Type::Resolver &resolve) {
  auto type = constantType(payload, resolve);
  if (type.indirect())
    throw Error("constant", "constant data must use inline types");
  const auto &value = payload.at("resources").at("value");
  type.validate(value);
  return {std::move(type), value};
}

Constant Constant::read(SemanticRead node, const Type::Resolver &resolve) {
  if (node.kind != NodeKind::Constant)
    throw Error("constant", "expected a typed constant");
  if (node.dependencies != layoutEdges(node.payload.at("resources").at("type")))
    throw Error("constant", "declared edges do not match constant type references");
  return parse(node.payload, resolve);
}

Value Constant::payload() const {
  return Object{{"format", Format},
                {"resources", Object{{"type", type.value()}, {"value", value}}}};
}

Node makeConstant(NodeID id, const Type &type, Value value, Value metadata) try {
  if (type.indirect())
    throw Error("constant", "constant data must use inline types");
  type.validate(value);
  return Node(id, NodeKind::Constant, Constant{type, std::move(value)}.payload(), {},
              std::move(metadata));
} catch (const Error &e) {
  throw e.atNode(id.str());
}

Node constantNode(NodeID id, Value payload, Value metadata) try {
  auto type = constantType(payload, [](NodeID) { return Type{Type::I64}; });
  if (type.indirect())
    throw Error("constant", "constant data must use inline types");
  const auto &resources = payload.at("resources");
  auto edges = layoutEdges(resources.at("type"));
  if (edges.empty())
    type.validate(resources.at("value"));
  return Node(id, NodeKind::Constant, std::move(payload), std::move(edges),
              std::move(metadata));
} catch (const Error &e) {
  throw e.atNode(id.str());
}

bool validCapability(std::string_view name) {
  if (name.size() > 127)
    return false;
  while (true) {
    auto dot = name.find('.');
    if (!Type::validLabel(name.substr(0, dot)))
      return false;
    if (dot == std::string_view::npos)
      return true;
    name.remove_prefix(dot + 1);
  }
}

Digest capabilityKey(std::string_view name, const CallInterface &sig) {
  return hash("capability", encode(Array{name, sig.value()}));
}

Object capabilityTable(const Capabilities &caps) {
  Object table;
  for (const auto &[name, sig] : caps)
    table.emplace(name, sig.value());
  return table;
}

Object Signature::description() const {
  Object out{{"interface", value()}, {"effects", effects.value()}};
  if (!capabilities.empty())
    out.emplace("capabilities", capabilityTable(capabilities));
  if (!failure.empty())
    out.emplace("failure", failure);
  return out;
}
Signature Signature::fromPayload(const Value &v, const Type::Resolver &resolve) {
  auto sig = parse(v.at("interface"), resolve);
  sig.effects = Effects::parse(v.at("effects"));
  if (auto *failure = v.find("failure")) {
    sig.failure = failure->string();
    auto &result = sig.result;
    bool boolean = sig.failure == "false" && result == Type::Bool;
    bool record = (sig.failure == "error" || sig.failure == "status") &&
                  result.kind() == Type::Kind::Record &&
                  result.part(result.index(sig.failure)) == Type::I64;
    if (!boolean && !record)
      throw Error("type",
                  "failure requires false for a boolean or an i64 error or status field");
  }
  if (sig.hasCollections() && !sig.effects.memory)
    throw Error("effects", "collection interfaces require the memory effect");
  if (auto *table = v.find("capabilities")) {
    const auto &caps = table->object();
    if (caps.empty() || caps.size() > MaxCapabilities)
      throw Error("capability", "expected 1..32 capability declarations");
    for (const auto &[name, descriptor] : caps) {
      if (!validCapability(name))
        throw Error("capability", "invalid capability name");
      auto external = CallInterface::external(descriptor, resolve);
      if (external.buffers && !sig.effects.memory)
        throw Error("effects", "buffered external operations require the memory effect");
      sig.capabilities.emplace(name, std::move(external));
    }
  }
  return sig;
}
Signature Signature::parse(const Value &v, const Type::Resolver &resolve) {
  try {
    auto sig = CallInterface::parse(v, resolve);
    return {std::move(sig.parameters), std::move(sig.result)};
  } catch (const Error &e) {
    auto error = e;
    if (error.location &&
        (error.location->field == "result" || error.location->field == "params"))
      error.location->field = "interface." + error.location->field;
    throw error;
  }
}
Value CallInterface::value() const {
  Array params;
  for (const auto &param : parameters)
    params.emplace_back(param.value());
  Object fields{{"params", std::move(params)}, {"result", result.value()}};
  if (buffers)
    fields.emplace("buffers",
                   Object{{"lifetime", "call"},
                          {"inputs", Array(buffers->inputs.begin(), buffers->inputs.end())},
                          {"result", buffers->output}});
  return fields;
}
CallInterface CallInterface::parse(const Value &v, const Type::Resolver &resolve) {
  if (v.object().size() != 2 || v.at("params").array().size() > MaxParameters)
    throw Error("signature", "expected params (up to 8) and result");
  auto resultType = [&]() {
    try {
      return Type::parse(v.at("result"), resolve);
    } catch (const Error &e) {
      throw detail::located(e, "result", v.at("result"), v.at("result"));
    }
  }();
  CallInterface sig{{}, std::move(resultType)};
  for (const auto &p : v.at("params").array()) {
    try {
      sig.parameters.push_back(Type::parse(p, resolve));
    } catch (const Error &e) {
      throw detail::located(e, "params", v.at("params"), p);
    }
  }
  if (sig.inputWidth() > MaxSlots)
    throw Error("signature", "parameter list exceeds 64 scalar slots");
  if (sig.result.borrowed())
    throw Error("lifetime", "a borrowed collection cannot escape its function");
  if (sig.result.kind() == Type::Kind::Range ||
      std::ranges::any_of(sig.parameters,
                          [](const Type &t) { return t.kind() == Type::Kind::Range; }))
    throw Error("signature", "ranges are local iteration values");
  return sig;
}
bool CallInterface::hasCollections() const {
  return result.collection() || std::ranges::any_of(parameters, &Type::collection);
}

namespace {
unsigned bufferKind(const Type &type) {
  if (!type.collection())
    return 0;
  const auto &storage = type.storage();
  using K = Type::Kind;
  if (storage.kind() == K::Bytes || storage.kind() == K::Text ||
      (storage.kind() == K::DynamicVector && storage.part(0) == Type::I64))
    return gc_kind(storage.storageFormat());
  throw Error("capability", "expected bytes, string or vector<i64> for an external buffer");
}
} // namespace

CallInterface CallInterface::external(const Value &v, const Type::Resolver &resolve) {
  if (!v.find("buffers")) {
    auto sig = parse(v, resolve);
    if (sig.hasCollections())
      throw Error("capability", "external collections require explicit buffer limits");
    return sig;
  }
  auto fields = v.object();
  fields.erase("buffers");
  auto sig = parse(fields, resolve);
  const auto &contract = v.at("buffers");
  if (!sig.hasCollections() || contract.object().size() != 3 ||
      contract.at("lifetime") != "call" ||
      contract.at("inputs").array().size() != sig.parameters.size())
    throw Error("capability",
                "expected call-scoped buffers with one byte limit per input and result");
  auto bound = [](const Type &t, const Value &limit) -> size_t {
    auto n = limit.unsignedInteger();
    auto kind = bufferKind(t);
    if (n > MaxExternalBytes || (!n != !kind) || (kind == GC_VECTOR && n % 8))
      throw Error(
          "capability",
          "expected zero for inline values or 1..65536 bytes aligned to the buffer element");
    return n;
  };
  Buffers limits{{}, bound(sig.result, contract.at("result"))};
  size_t remaining = MaxExternalBytes;
  for (size_t i = 0; i < sig.parameters.size(); ++i) {
    auto &type = sig.parameters[i];
    if (type.collection() && type.kind() != Type::Kind::View)
      throw Error("lifetime",
                  "external collection arguments must be immutable call-scoped views");
    auto n = bound(type, contract.at("inputs").array()[i]);
    if (n > remaining)
      throw Error("capability", "combined external input limits exceed 65536 bytes");
    remaining -= n;
    limits.inputs.push_back(n);
  }
  sig.buffers = std::move(limits);
  return sig;
}

uint64_t CallInterface::bufferLayout() const {
  // One byte per parameter, zero for inline values. Six bits address a
  // descriptor in the 64-word frame, two identify the transfer encoding.
  static_assert(MaxParameters <= 8 && MaxSlots <= 64);
  if (parameters.size() > MaxParameters || inputWidth() > MaxSlots)
    throw Error("signature", "external buffer layout exceeds the call frame");
  uint64_t layout = 0;
  size_t slot = 0;
  for (size_t i = 0; i < parameters.size(); ++i) {
    if (auto kind = bufferKind(parameters[i]))
      layout |= (uint64_t(kind << 6) | slot) << (8 * i);
    slot += parameters[i].width();
  }
  return layout;
}

unsigned CallInterface::outputKind() const { return bufferKind(result); }
void CallInterface::validate(const Array &arguments) const {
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
  auto needsFrame = [](const Type &t) { return t != Type::Bool && t != Type::I64; };
  return effects.input || effects.output || effects.memory || !capabilities.empty() ||
         needsFrame(result) || std::any_of(parameters.begin(), parameters.end(), needsFrame);
}
size_t CallInterface::inputWidth() const {
  size_t width = 0;
  for (const auto &type : parameters)
    width += type.width();
  return width;
}
std::vector<int64_t> CallInterface::flatten(const Array &arguments) const {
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
  if (hasTarget())
    out.emplace_back(target.str());
  else if (op == Op::External)
    out.emplace_back(capability);
  else if (staticText())
    out.emplace_back(*text);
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
  if (expr.hasTarget())
    expr.target = NodeID::parse(v[2].string());
  else if (expr.op == Op::External)
    expr.capability = v[2].string();
  else if (expr.staticText()) {
    auto expected = expr.op == Op::EmitText      ? Type(Type::I64)
                    : expr.op == Op::TextLiteral ? Type::string()
                                                 : Type::bytes();
    if (v.size() != 3 || expr.type != expected || v[2].string().size() > MaxStaticTextBytes)
      throw Error("encoding", "invalid static text expression");
    expr.text = std::make_shared<const std::string>(v[2].string());
  } else
    expr.number = v[2].integer();
  for (size_t i = 3; i < v.size(); ++i)
    expr.inputs.push_back(unpack(v[i]));
  return expr;
}
std::string Function::serialize() const {
  Object calls;
  for (const auto &[callee, signature] : callees)
    calls.emplace(callee.str(), signature.description());
  Object result{{"id", id.str()},
                {"signature", sig.description()},
                {"body", body.pack()},
                {"calls", std::move(calls)}};
  if (taskGroup)
    result["task_group"] = true;
  return encode(result);
}
Function Function::deserialize(std::string_view bytes) {
  auto value = decode(bytes);
  Function function{NodeID::parse(value.at("id").string()),
                    Signature::fromPayload(value.at("signature")),
                    Expr::unpack(value.at("body")),
                    {}};
  function.taskGroup = value.find("task_group") != nullptr;
  for (const auto &[id, sig] : value.at("calls").object())
    function.callees.emplace(NodeID::parse(id), Signature::fromPayload(sig));
  return function;
}

Node functionNode(NodeID id, Value payload, Value metadata) {
  std::vector<Dependency> edges;
  try {
    if (auto *tasks = payload.find("tasks")) {
      auto body = TaskGroup::parse(*tasks).body(payload.at("interface").at("result"));
      auto &fields = std::get<Object>(payload.data);
      if (auto *provided = payload.find("body"); provided && *provided != body)
        throw Error("task_group", "edit the tasks declaration instead of its generated body");
      fields["body"] = std::move(body);
      fields.try_emplace("effects", Array{});
    }
    if (structuredBody(payload.at("body"))) {
      auto &fields = std::get<Object>(payload.data);
      expandStructured(fields.at("body"), payload.at("interface").at("result"));
      fields.try_emplace("effects", "infer");
    }
    detail::eachSignatureReference(payload, [&](const Value &ref) { addLayout(ref, edges); });
    const auto &root = payload.at("body");
    collect(root, root, edges, 0);
  } catch (const Error &e) {
    throw e.atNode(id.str());
  }
  return Node(id, NodeKind::Function, std::move(payload), std::move(edges),
              std::move(metadata));
}
Node makeFunction(NodeID id, const Signature &sig, Value body, Value metadata) {
  auto fields = sig.description();
  fields["body"] = std::move(body);
  return functionNode(id, std::move(fields), std::move(metadata));
}
} // namespace graphc
