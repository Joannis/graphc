#include "Templates.h"
#include <algorithm>
#include <set>

namespace graphc::library {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("generic", std::move(message));
}
void fields(const Value &v, std::initializer_list<std::string_view> names) {
  require(v.object().size() == names.size(), "unexpected parameter fields");
  for (auto k : names)
    (void)v.at(k);
}
std::string mode(const Type &t) {
  if (t.kind() == Type::Kind::View)
    return "view";
  if (t.kind() == Type::Kind::Mut)
    return "mut";
  require(t.kind() != Type::Kind::Range, "range is not a signature type");
  return t.owner() ? "owner" : "copy";
}
void choices(const Value &options, const std::set<std::string> &known) {
  std::set<std::string> seen;
  for (auto &item : options.array())
    require(known.contains(item.string()) && seen.insert(item.string()).second,
            "unsupported or duplicate choice");
  require(!seen.empty(), "empty choice set");
}
void declared(const Value &param) {
  auto &kind = param.at("kind").string();
  if (kind == "type") {
    if (param.find("ownership"))
      fields(param, {"kind", "ownership"});
    else
      fields(param, {"kind"});
  } else if (kind == "dimension") {
    fields(param, {"kind", "min", "max"});
    require(param.at("min").unsignedInteger() <= param.at("max").unsignedInteger() &&
                param.at("max").unsignedInteger() <= MaxIterations,
            "expected an inclusive dimension interval within 0..16777216");
  } else if (kind == "ownership" || kind == "precision") {
    fields(param, {"kind", "one_of"});
    if (kind == "ownership")
      choices(param.at("one_of"), {"copy", "owner", "view", "mut"});
    else
      choices(param.at("one_of"), {"f32", "f64"});
  } else if (kind == "effects") {
    fields(param, {"kind", "allow"});
    (void)Effects::parse(param.at("allow"));
  } else if (kind == "function") {
    fields(param, {"kind", "interface", "effects", "laws"});
    if (!param.at("laws").array().empty())
      choices(param.at("laws"), {"associative", "commutative", "idempotent"});
  } else
    throw Error("generic", "unknown parameter kind " + kind);
}

class Substitution {
  const Value &parameters, &bindings;
  std::set<std::string> used;
  std::map<std::string, size_t> sizes;
  size_t remaining = MaxStaticTextBytes;

  const Value &lookup(const Value &key) {
    auto &name = key.string();
    require(parameters.find(name), "undeclared parameter " + name);
    used.insert(name);
    auto &v = bindings.at(name);
    auto &n = sizes[name];
    if (!n)
      n = encode(v).size();
    if (n > remaining)
      throw Error("limit", "specialization exceeds substitution budget");
    remaining -= n;
    return v;
  }

public:
  Substitution(const Value &params, const Value &args) : parameters(params), bindings(args) {
    require(parameters.object().size() == bindings.object().size(),
            "incomplete or extra bindings");
  }
  Value expand(const Value &v, unsigned depth = 0) {
    if (depth > 96)
      throw Error("limit", "template nesting exceeds 96");
    if (auto *obj = std::get_if<Object>(&v.data)) {
      if (auto *parameter = v.find("$param")) {
        fields(v, {"$param"});
        return lookup(*parameter);
      }
      if (auto *q = v.find("$qualify")) {
        fields(v, {"$qualify", "type"});
        auto &ownership = lookup(*q).string();
        require(parameters.at(q->string()).at("kind") == "ownership",
                "expected ownership parameter");
        auto type = Type::parse(expand(v.at("type"), depth + 1));
        if (ownership == "view")
          type = Type::view(type);
        else if (ownership == "mut")
          type = Type::mut(type);
        require(mode(type) == ownership, "ownership does not match storage");
        return type.value();
      }
      Object result;
      for (auto &[key, child] : *obj)
        result.emplace(key, expand(child, depth + 1));
      return result;
    }
    if (auto *list = std::get_if<Array>(&v.data)) {
      Array result;
      for (auto &item : *list)
        result.push_back(expand(item, depth + 1));
      return result;
    }
    return v;
  }
  void check(std::map<std::string, Signature> &signatures, Object &callbacks) {
    for (auto &[name, param] : parameters.object()) {
      auto &v = bindings.at(name);
      auto &kind = param.at("kind").string();
      if (kind == "type") {
        auto type = Type::parse(v);
        require(type.value() == v, "type binding must be a canonical concrete type");
        if (auto *ownership = param.find("ownership"))
          require(expand(*ownership) == mode(type), "ownership mismatch for " + name);
      } else if (kind == "precision" || kind == "ownership") {
        auto &allowed = param.at("one_of").array();
        require(std::ranges::find(allowed, v) != allowed.end(),
                "choice not permitted for " + name);
      } else if (kind == "dimension") {
        auto n = v.unsignedInteger();
        require(n >= param.at("min").unsignedInteger() &&
                    n <= param.at("max").unsignedInteger(),
                "dimension out of range for " + name);
      } else if (kind == "effects") {
        auto allowed = Effects::parse(param.at("allow"));
        auto actual = Effects::parse(v);
        require(actual.value() == v, "use the canonical effect order");
        require((!actual.input || allowed.input) && (!actual.output || allowed.output) &&
                    (!actual.memory || allowed.memory),
                "effects exceed bound for " + name);
      } else {
        callbacks.emplace(name, NodeID::parse(v.string()).str());
        auto sig = Signature::fromPayload(Object{{"interface", expand(param.at("interface"))},
                                                 {"effects", expand(param.at("effects"))}});
        signatures.emplace(name, std::move(sig));
      }
    }
    for (auto &[name, _] : parameters.object())
      require(used.contains(name), "unused parameter " + name);
  }
};
} // namespace

void validateTemplate(const Value &data) {
  fields(data, {"format", "version", "parameters", "definition"});
  auto &params = data.at("parameters").object();
  require(!params.empty() && params.size() <= 16, "expected 1..16 parameters");
  for (auto &[name, spec] : params) {
    require(Type::validLabel(name), "invalid parameter name");
    declared(spec);
  }
  fields(data.at("definition"), {"interface", "effects", "body"});
}

SpecializationPlan specialize(NodeID source, SemanticRead declaration,
                              const Value &bindings) {
  auto &data = declaration.payload;
  require(declaration.kind == NodeKind::Operation && data.at("format") == Template &&
              declaration.dependencies.empty(),
          "expected a semantic template");
  validateTemplate(data);
  Substitution subst(data.at("parameters"), bindings);
  auto definition = subst.expand(data.at("definition"));
  std::map<std::string, Signature> signatures;
  Object callbacks;
  subst.check(signatures, callbacks);
  // Frozen semantic bindings define the subject. A new template revision
  // needs an explicit resolution, even if its printed name is unchanged.
  auto key = hash("specialization/1",
                  encode(Array{source.str(), declaration.revision.hex(), bindings}))
                 .hex();
  auto entry = NodeID::named("template/subject/" + key);
  auto function = functionNode(entry, std::move(definition));
  (void)Signature::fromPayload(function.payload);
  std::set<NodeID> actual, expected;
  for (auto edge : function.dependencies) {
    require(edge.kind == DependencyKind::Implementation,
            "template bodies use concrete layouts and explicit function parameters");
    actual.insert(edge.target);
  }
  for (auto &[_, callback] : callbacks)
    expected.insert(NodeID::parse(callback.string()));
  require(actual == expected, "all and only bound callbacks must be called");
  auto manifest = record(NodeID::named("template/resolution/" + key),
                         Object{{"format", Specialization},
                                {"template", source.str()},
                                {"revision", declaration.revision.hex()},
                                {"bindings", bindings},
                                {"callbacks", std::move(callbacks)},
                                {"entry", entry.str()}});
  return {std::move(function), std::move(manifest), std::move(signatures)};
}

Value templateExample() {
  Object t{{"$param", "T"}}, n{{"$param", "N"}}, f{{"$param", "F"}}, e{{"$param", "E"}};
  Object params{{"T", Object{{"kind", "type"}, {"ownership", "copy"}}},
                {"N", Object{{"kind", "dimension"}, {"min", 1}, {"max", 32}}},
                {"E", Object{{"kind", "effects"}, {"allow", Array{}}}},
                {"F", Object{{"kind", "function"},
                             {"interface", Object{{"params", Array{t, t}}, {"result", t}}},
                             {"effects", e},
                             {"laws", Array{"associative", "commutative"}}}}};
  Object seq{{"array", t}, {"length", n}};
  Object definition{{"interface", Object{{"params", Array{seq, t}}, {"result", t}}},
                    {"effects", e},
                    {"body", Array{"reduce", f, Array{"arg", 0}, Array{"arg", 1}}}};
  return Object{{"format", Template},
                {"version", 1},
                {"parameters", params},
                {"definition", definition}};
}
} // namespace graphc::library
