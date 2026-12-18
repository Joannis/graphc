#include "Generics.h"
#include <algorithm>

namespace graphc::library {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("generic", std::move(message));
}
NodeID ref(const Value &payload, std::string_view key) {
  return NodeID::parse(payload.at(key).string());
}

// Storage slots erase scalar kinds. Inspect the declared type instead.
bool exactValue(const Type &type) {
  if (type.indirect() || type.kind() == Type::Kind::Float || type.recursive())
    return false;
  if (type.scalar() || type.kind() == Type::Kind::Enum)
    return true;
  for (size_t i = 0; i < type.length(); ++i)
    if (!exactValue(type.part(i)))
      return false;
  return true;
}

Role classify(const Value &type) {
  if (type == "$T")
    return Role::Element;
  if (type == Value(Object{{"view", Object{{"vector", "$T"}}}}))
    return Role::View;
  if (auto *shape = std::get_if<Object>(&type.data); shape && shape->size() == 2) {
    if (shape->contains("array") && type.at("array") == "$T") {
      if (type.at("length") == "$N")
        return Role::Window;
      require(type.at("length").unsignedInteger() >= 1 &&
                  type.at("length").unsignedInteger() <= MaxSlots,
              "invalid parameterized array length");
      return Role::Array;
    }
    if (type == Value(Object{{"vector", "$T"}, {"capacity", "$N"}}))
      return Role::Window;
  }
  require(type == "i64" || type == "bool", "unsupported generic type position");
  return Role::Fixed;
}

Value exampleValue(Role role, const Type &concrete, const Value &value) {
  auto element = [](const Type &t, const Value &symbol) -> Value {
    // All supported element types have a canonical all-zero encoding. A
    // portable nonzero symbol must be representable even by signed i8.
    if (symbol == 0)
      return t.expand(std::vector<int64_t>(t.width()));
    require(t.kind() == Type::Kind::Integer && symbol.unsignedInteger() <= 127,
            "nonzero element example requires a portable integer");
    return symbol;
  };
  if (role == Role::Element)
    return element(concrete, value);
  if (role == Role::Fixed)
    return value;
  auto t = concrete.storage().part(0);
  if (role == Role::Window)
    return Array(concrete.length(), element(t, value));
  require(value.array().size() <= MaxSlots, "generic fixture is too large");
  Array result;
  for (auto &item : value.array())
    result.push_back(element(t, item));
  return result;
}
} // namespace

Family::Family(const Value &data)
    : pattern(data.at("interface")), parameters(data.at("parameters")),
      example(data.at("example")) {
  const auto &param = parameters.at("T");
  ordered = param.at("requires") == "total_order";
  require(param.object().size() == 1 && (ordered || param.at("requires") == "copy"),
          "expected T with total_order or copy");
  sized = parameters.find("N");
  require(parameters.object().size() == (sized ? 2u : 1u), "unexpected parameter");
  if (sized) {
    auto &n = parameters.at("N");
    require(n.object().size() == 2 && n.at("min").integer() >= 1 &&
                n.at("max").integer() >= n.at("min").integer() &&
                n.at("max").integer() < int64_t(MaxSlots),
            "expected an inclusive size interval within 1..63");
  }
  require(pattern.object().size() == 2 &&
              pattern.at("params").array().size() <= MaxParameters,
          "invalid generic signature");
  for (auto &type : pattern.at("params").array())
    inputs.push_back(classify(type));
  result = classify(pattern.at("result"));
  require(result != Role::Window && result != Role::View,
          "variable-length inputs must have an inline, fixed-shape result");
  require(std::ranges::any_of(inputs, [](auto r) { return r != Role::Fixed; }),
          "missing element parameter in inputs");
  require(sized == (std::ranges::find(inputs, Role::Window) != inputs.end()),
          "declare N exactly when the signature uses a length parameter");
  if (std::ranges::find(inputs, Role::View) != inputs.end())
    require(ordered, "vector views require a one-word integer element");
  require(example.object().size() == 2 && example.at("args").array().size() == inputs.size(),
          "expected an example with arguments and expected result");
  example.at("expected");
  Object carrier{{"T", "i64"}};
  if (sized)
    carrier["N"] = parameters.at("N").at("max");
  (void)sample(carrier);
  (void)representative();
}

Signature Family::specialize(const Type &t, size_t n, bool prototype) const {
  auto substitute = [&](const Value &type, Role role) {
    switch (role) {
    case Role::Fixed:
      return Type::parse(type);
    case Role::Element:
      return t;
    case Role::Array:
      return Type::array(t, type.at("length").unsignedInteger());
    case Role::Window:
      if (prototype || type.find("vector"))
        return Type::vector(t, n);
      return Type::array(t, n);
    case Role::View:
      return Type::view(Type::vector(t));
    }
    throw Error("generic", "unexpected type parameter");
  };
  Signature sig;
  for (size_t i = 0; i < inputs.size(); ++i)
    sig.parameters.push_back(substitute(pattern.at("params").array()[i], inputs[i]));
  sig.result = substitute(pattern.at("result"), result);
  sig.effects.memory = sig.hasCollections();
  return Signature::fromPayload(sig.description());
}

Signature Family::representative() const {
  return specialize(Type::I64, sized ? parameters.at("N").at("max").unsignedInteger() : 0,
                    true);
}

Signature Family::signature(const Value &bindings) const {
  require(bindings.object().size() == parameters.object().size(),
          "unbound or unexpected generic parameter");
  const auto &t = bindings.at("T");
  auto element = Type::parse(t);
  require(element.value() == t && !element.indirect(), "T must be a canonical inline value");
  if (ordered)
    require(element.kind() == Type::Kind::Integer, "total_order requires an integer element");
  if (!ordered) {
    // Floating point equality and bit equality need separate laws.
    require(exactValue(element),
            "copy transfer excludes floating-point lanes and recursive encodings");
  }
  size_t size = 0;
  if (sized) {
    size = bindings.at("N").unsignedInteger();
    const auto &n = parameters.at("N");
    require(size >= n.at("min").unsignedInteger() && size <= n.at("max").unsignedInteger(),
            "N is outside its declared interval");
  }
  return specialize(element, size, false);
}

Value Family::sample(const Value &bindings) const {
  auto sig = signature(bindings);
  Array args;
  for (size_t i = 0; i < inputs.size(); ++i)
    args.push_back(exampleValue(inputs[i], sig.parameters[i], example.at("args").array()[i]));
  auto expected = exampleValue(result, sig.result, example.at("expected"));
  sig.validate(args);
  sig.result.validate(expected);
  return Object{{"args", std::move(args)}, {"expected", std::move(expected)}};
}

std::optional<Object> Family::infer(const Value &request) const {
  Object bindings;
  if (auto *given = request.find("bindings"))
    bindings = given->object();
  if (auto *params = request.find("params")) {
    if (!unify(pattern.at("params"), *params, bindings))
      return {};
  }
  if (!bindings.contains("T") || (sized && !bindings.contains("N")))
    return {};
  auto sig = signature(bindings);
  Object substitution;
  if (auto *out = request.find("output");
      out && !unify(*out, sig.result.value(), substitution))
    return {};
  return bindings;
}

Node generic(const Node &impl, NodeID contract, const Value &declaration) {
  require(is(impl, Implementation), "expected an implementation prototype");
  auto fields = declaration.object();
  require(fields.size() == 4 && fields.contains("version") && fields.contains("parameters") &&
              fields.contains("interface") && fields.contains("example"),
          "expected version, parameters, interface and example");
  fields["format"] = Generic;
  fields["subject"] = impl.payload.at("subject");
  fields["implementation"] = impl.id.str();
  fields["contract"] = contract.str();
  auto key = hash("library/family/1", encode(Array{impl.id.str(), fields.at("interface")}));
  return record(NodeID::named("library/family/" + key.hex()), std::move(fields));
}

NodeID instanceSubject(NodeID family, const Value &bindings) {
  auto key = hash("library/instance/1", encode(Array{family.str(), bindings}));
  return NodeID::named("library/subject/" + key.hex());
}

NodeID instanceSource(const Value &data) {
  require(data.object().size() == 4 && data.at("format") == Instance,
          "invalid generic derivation");
  Digest::parse(data.at("revision").string());
  data.at("bindings").object();
  return ref(data, "generic");
}

std::vector<Node> instantiate(const Snapshot &snapshot, const Node &source,
                              const Value &bindings) {
  const auto &data = source.payload;
  Family family(data);
  auto sig = family.signature(bindings);
  auto prototype = Entry::read(snapshot, snapshot.at(ref(data, "implementation")));
  auto id = instanceSubject(source.id, bindings);
  auto fn = makeFunction(id, sig, snapshot.at(prototype.subject).payload.at("body"));
  auto claim = snapshot.at(ref(data, "contract")).payload.object();
  claim["subject"] = id.str();
  claim["instance"] = Object{{"format", Instance},
                             {"generic", source.id.str()},
                             {"revision", source.revision.hex()},
                             {"bindings", bindings}};
  auto contract = contractNode(NodeID::named(id.str() + "/contract"), std::move(claim));
  auto test = family.sample(bindings).object();
  test["subject"] = id.str();
  auto unit = testNode(NodeID::named(id.str() + "/unit"), std::move(test));
  auto &cap = prototype.capability->payload;
  auto &app = prototype.applicability->payload;
  auto &spec = prototype.specification->payload;
  Object details{
      {"key", cap.at("key")},
      {"description", cap.at("description")},
      {"terms", cap.at("terms")},
      {"capability_version", cap.at("version")},
      {"specification_version", spec.at("version")},
      {"properties", spec.at("properties")},
      {"version", data.at("version")},
      {"variant", "family_" + hash("variant/1", source.id.str()).hex().substr(0, 40)},
      {"strategy", prototype.implementation->payload.at("strategy")}};
  for (auto key : {"targets", "features", "constraints", "numeric", "limitations"})
    details[key] = app.at(key);
  auto members = library::bindings(id, sig, details, std::array{unit.id}, &contract);
  std::vector<Node> result;
  result.emplace_back(std::move(fn));
  result.emplace_back(std::move(contract));
  result.emplace_back(std::move(unit));
  for (auto &node : members)
    result.push_back(std::move(node));
  return result;
}
} // namespace graphc::library
