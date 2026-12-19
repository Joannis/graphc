#include "Bounds.h"
#include "Dataflow.h"
#include "graphc/Packages/Native.h"
#include <algorithm>
#include <set>

namespace graphc::library {
namespace {
using Words = std::set<std::string, std::less<>>;
std::string text(const Value &data, std::string_view field, std::string fallback = {}) {
  if (auto *value = data.find(field))
    return value->string();
  return fallback;
}
bool flag(const Value &data, std::string_view field) {
  auto *value = data.find(field);
  return value && value->boolean();
}
bool includes(const Value &list, const Value &key) {
  return std::ranges::find(list.array(), key) != list.array().end();
}

void addUnique(Array &list, const Value &item) {
  if (std::ranges::find(list, item) == list.end())
    list.push_back(item);
}

std::string propertyName(std::string name) {
  if (name == "ordering_correctness" || name == "sorted(output)")
    return "sorted";
  if (name == "permutation_preservation" || name == "permutation(input, output)")
    return "permutation";
  if (name == "length(output) == length(input)")
    return "length_preserved";
  return name;
}

void constraints(Match &m, const Value &request) {
  auto failure = checkBounds(m.resources, request);
  if (!failure.empty())
    m.reject(failure.at("code").string(), failure.at("detail"),
             failure.at("status").string());
  auto *bounds = request.find("constraints");
  if (!bounds)
    return;
  auto &app = m.entry->applicability->payload;
  for (auto &[key, wanted] : bounds->object()) {
    if (key == "stable")
      continue;
    if (key == "numeric" || key == "numeric_semantics") {
      if (wanted != app.at("numeric"))
        m.reject("numeric_semantics_mismatch", app.at("numeric"));
      else if (wanted == "i32_modular" && m.entry->sig.result != Type::I32)
        m.reject("numeric_format_mismatch", m.entry->sig.result.value());
      else if (wanted == "binary64" && m.entry->sig.result != Type::F64)
        m.reject("numeric_format_mismatch", m.entry->sig.result.value());
      else if (wanted == "graphc_exact" &&
               m.machine.at("arithmetic").at("floating_rounding") != "not_applicable")
        m.reject("floating_error_bound_unverified", wanted, "unknown");
      else if (wanted != "graphc_exact" && wanted != "i32_modular" && wanted != "binary64")
        m.reject("unknown_numeric_model", wanted, "unknown");
      continue;
    }
    if (key == "precision_bits" || key == "width_bits") {
      auto &type = m.entry->sig.result;
      if (!type.numeric())
        m.reject("unknown_numeric_precision", wanted, "unknown");
      else {
        unsigned bits = key == "precision_bits" && type.kind() == Type::Kind::Float
                            ? (type.bits() == 64 ? 53 : 24)
                            : type.bits();
        if (wanted.unsignedInteger() != bits)
          m.reject("numeric_precision_mismatch", bits);
      }
      continue;
    }
    if (key == "rounding") {
      auto &mode = m.machine.at("arithmetic").at("floating_rounding");
      if (wanted != mode)
        m.reject("rounding_mismatch", mode);
      continue;
    }
    if (key == "in_place" || key == "order") {
      auto *actual = app.at("constraints").find(key);
      if (!actual || (key == "order" && wanted != "ascending"))
        m.reject("unknown_constraint", key, "unknown");
      else if (*actual != wanted)
        m.reject("constraint_mismatch", key);
      else if (key == "in_place" && (wanted.boolean() || m.entry->sig.hasCollections()))
        m.reject("ownership_guarantee_unverified", key, "unknown");
      continue;
    }
    if (aggregateMetric(key)) {
      if (metric(key) == "auxiliary_memory" &&
          m.resources.at("auxiliary_memory").find("upper"))
        m.checks["memory_analysis"] = m.resources.at("auxiliary_memory");
      continue;
    }
    auto it = m.resources.find(metric(key));
    if (it == m.resources.end()) {
      m.reject("unknown_constraint", key, "unknown");
      continue;
    }
    auto *upper = it->second.find("upper");
    if (wanted.integer() < 0)
      throw Error("range", "expected nonnegative resource bound");
    if (!upper)
      m.reject("resource_bound_unknown", key, "unknown");
    else if (upper->integer() > wanted.integer())
      m.reject("resource_bound_exceeded",
               Object{{"resource", key}, {"upper", *upper}, {"maximum", wanted}});
  }
}

void permissions(Match &m, const Matcher &matcher, const Value &request) {
  if (m.entry->sig.capabilities.empty())
    return;
  auto mode = text(request, "external");
  if (mode != "live" && mode != "replay" && mode != "native") {
    m.reject("external_permission_required", capabilityTable(m.entry->sig.capabilities),
             "conditional");
    return;
  }
  const auto &external = m.entry->applicability->payload.at("external");
  bool native = packages::isNativeABI(external.at("abi"));
  if (mode != "replay" && (mode == "native") != native)
    m.reject("external_abi_mismatch", external.at("abi"));
  if (mode == "live" && !native && !matcher.replay) {
    for (auto &[name, abi] : m.entry->sig.capabilities) {
      try {
        if (!matcher.grants)
          throw Error("permission", "no launcher grants");
        matcher.grants->require(name, abi);
      } catch (const Error &) {
        m.reject("missing_launcher_grant", name, "conditional");
      }
    }
  }
  Object check{{"mode", mode},
               {"assumptions", external.at("assumptions")},
               {"abi", external.at("abi")},
               {"version", external.at("version")}};
  if (native) {
    check["library"] = external.at("library");
    if (auto *options = external.find("options"))
      check["options"] = *options;
    check["operator_link_required"] = mode == "native";
    Object ownership;
    for (const auto &[name, _] : m.entry->sig.capabilities)
      ownership[name] = external.at("operations").at(name).at("ownership");
    check["ownership"] = std::move(ownership);
  }
  m.checks["external"] = std::move(check);
  if (!flag(request, "trust_external"))
    m.reject("external_assumptions", external.at("assumptions"), "conditional");
}

void requireEvidence(Match &m, Engine &engine, const Target &target, const Value &request) {
  if (!request.find("evidence"))
    return;
  for (auto &name : request.at("evidence").array()) {
    if (name == "formal_proof")
      continue; // checked against the precise formula below
    if (name == "target_validation") {
      try {
        m.checks[name.string()] =
            Object{{"scope", "object_emission"},
                   {"triple", target.triple},
                   {"objects", library::targetObjects(engine, m.entry->subject)}};
      } catch (const Error &error) {
        m.reject("target_validation_failed", diagnostic(error), "unknown");
      }
      continue;
    }
    if (boundEvidence(name.string())) {
      if (name == "memory_analysis")
        m.checks[name.string()] = m.resources.at("auxiliary_memory");
      else if (name == "complexity_analysis")
        m.checks[name.string()] = m.resources.at("complexity");
      else if (name == "execution_analysis")
        m.checks[name.string()] = m.resources.at("execution_steps");
      continue;
    }
    if (name == "type_check" || name == "effect_analysis") {
      auto check = name == "type_check" ? engine.run("type_check", m.entry->subject)
                                        : m.entry->profile(engine);
      m.checks[name.string()] = check.output.hex();
      continue;
    }
    if (!target.isNative()) {
      m.reject("target_evidence_unavailable", target.triple, "unknown");
      continue;
    }
    Array records;
    for (const auto &ref : m.entry->evidence->payload.at("obligations").array()) {
      const auto &node = engine.view().at(NodeID::parse(ref.string()));
      if (method(node) != name)
        continue;
      auto result = checkObligation(engine, node.id);
      records.emplace_back(Object{{"obligation", ref},
                                  {"key", result.key.hex()},
                                  {"artifact", result.output.hex()},
                                  {"status", graphc::name(result.status)}});
      if (result.status != Status::Passed)
        m.reject("failed_evidence", ref);
    }
    if (records.empty())
      m.reject("missing_evidence", name, "unknown");
    else
      m.checks[name.string()] = std::move(records);
  }
}
} // namespace

std::string architecture(const Target &target) {
  return target.triple.starts_with("x86_64") ? "x86_64" : "arm64";
}

std::optional<Target> targetFor(const Target &selected, const Value &request) {
  auto triple = text(request, "target", selected.triple);
  if (triple == "aarch64")
    triple = "arm64";
  if (triple == architecture(selected) || triple == "native" || triple == selected.triple)
    return selected;
  if (triple == "arm64")
    triple = "aarch64-unknown-linux-gnu";
  if (triple == "x86_64")
    triple = "x86_64-pc-linux-gnu";
  if (!includes(Target::triples(), triple))
    return {};
  return Target::forTriple(triple, selected.optimization);
}

Value normalize(const Value &request, std::string_view op) {
  static const Words common{"text",           "id",
                            "capability",     "generic",
                            "bindings",       "params",
                            "input",          "output",
                            "requires",       "ensures",
                            "properties",     "effects",
                            "evidence",       "evidence_policy",
                            "target",         "features",
                            "sizes",          "constraints",
                            "objectives",     "external",
                            "trust_external", "required_effects"};
  auto fields = request.object();
  for (auto &[key, value] : fields) {
    if (common.contains(key) || key == "memory_bytes")
      continue;
    if (op == "generalize" && key == "declaration")
      continue;
    if (op == "compose" && (key == "steps" || key == "result_step" || key == "recovery"))
      continue;
    if ((op == "compose" || op == "specialize") &&
        (key == "depth" || key == "resolution" || key == "test" || key == "via" ||
         key == "entry"))
      continue;
    if (op == "compare_implementations" && (key == "ids" || key == "from"))
      continue;
    if (op == "get_evidence" && (key == "verify" || key == "obligation"))
      continue;
    if (op == "get_counterexamples" && key == "retain")
      continue;
    if (op == "propose" && (key == "subject" || key == "description" || key == "contract" ||
                            key == "tests" || key == "replace"))
      continue;
    throw Error("field", "unknown semantic request field: " + key);
  }
  if (auto *family = request.find("generic"))
    (void)NodeID::parse(family->string());
  if (auto *bindings = request.find("bindings")) {
    if (!request.find("generic"))
      throw Error("field", "bindings require a generic UUID");
    for (auto &[key, value] : bindings->object())
      if (key != "T" && key != "N")
        throw Error("field", "unexpected generic binding: " + key);
  }
  if (auto *input = request.find("input")) {
    if (request.find("params"))
      throw Error("field", "input and params are exclusive");
    fields["params"] = Array{*input};
    fields.erase("input");
  }
  if (auto *params = request.find("params"); params && params->array().size() > MaxParameters)
    throw Error("range", "too many parameters");
  if (auto *sizes = request.find("sizes")) {
    validateSizes(*sizes);
    if (auto *args = sizes->find("arguments");
        args && fields.contains("params") &&
        fields.at("params").array().size() != args->array().size())
      throw Error("sizes", "expected one size or null per parameter");
  }
  if (text(request, "text").size() > 1024)
    throw Error("limit", "search text exceeds 1024 bytes");
  if (auto *bytes = request.find("memory_bytes");
      bytes && bytes->unsignedInteger() > MaxMemoryBytes)
    throw Error("range", "memory budget exceeds the execution limit");
  for (auto key : {"properties", "objectives", "evidence", "features", "required_effects"})
    if (auto *list = request.find(key)) {
      if (list->array().size() > 32)
        throw Error("limit", "too many requirements");
      for (auto &value : list->array())
        value.string();
    }
  if (auto *effects = request.find("effects")) {
    if (*effects == "none" || *effects == "pure")
      fields["effects"] = Array{};
    else {
      if (effects->array().size() > 64)
        throw Error("limit", "too many effect requirements");
      for (auto &effect : effects->array())
        effect.string();
    }
  }
  if (auto *mode = request.find("external");
      mode && *mode != "live" && *mode != "replay" && *mode != "native")
    throw Error("field", "external must be live, native or replay");
  Array properties, methods;
  if (auto *names = request.find("properties"))
    for (auto &item : names->array())
      addUnique(properties, propertyName(item.string()));
  if (auto *ensures = request.find("ensures")) {
    if (auto *list = std::get_if<Array>(&ensures->data);
        list && *ensures != Value(Array{"result"}) &&
        std::ranges::all_of(*list, [](const Value &v) {
          return std::holds_alternative<std::string>(v.data);
        })) {
      for (auto &item : *list)
        addUnique(properties, propertyName(item.string()));
      fields.erase("ensures");
    }
  }
  if (auto *c = request.find("constraints")) {
    if (c->object().size() > 32)
      throw Error("limit", "too many constraints");
    if (flag(*c, "stable"))
      addUnique(properties, "stable");
    if (auto *order = c->find("order"); order && *order == "ascending")
      addUnique(properties, "sorted");
  }
  if (auto *list = request.find("evidence"))
    for (auto &item : list->array())
      addUnique(methods, item == "proven" ? Value("formal_proof") : item);
  if (auto *policy = request.find("evidence_policy")) {
    auto add = [&](const Value &group) {
      for (auto &[key, level] : group.object()) {
        if (level != "proven")
          throw Error("field", "a property policy must require proven evidence");
        addUnique(properties, propertyName(key));
        addUnique(methods, "formal_proof");
      }
    };
    if (auto *list = std::get_if<Array>(&policy->data))
      for (auto &item : *list)
        add(item);
    else
      add(*policy);
    fields.erase("evidence_policy");
  }
  if (properties.size() > 16)
    throw Error("limit", "at most 16 named laws per request");
  if (!properties.empty())
    fields["properties"] = std::move(properties);
  else
    fields.erase("properties");
  if (!methods.empty())
    fields["evidence"] = std::move(methods);
  if (request.find("recovery"))
    expandRecovery(fields);
  if (request.find("steps")) {
    fields["steps"] = normalizeSteps(fields);
    if (auto *selected = request.find("result_step");
        selected && selected->unsignedInteger() == fields.at("steps").array().size() - 1)
      fields.erase("result_step");
  } else if (request.find("result_step")) {
    throw Error("field", "result_step requires explicit steps");
  }
  return fields;
}

namespace {
bool unifyPart(const Value &pattern, const Value &actual, Object &bindings,
               bool recordFields = false) {
  auto bind = [&](std::string variable) {
    if (!Type::validLabel(variable))
      throw Error("field", "invalid semantic parameter");
    auto [it, inserted] = bindings.try_emplace(variable, actual);
    return inserted || it->second == actual;
  };
  if (auto *key = std::get_if<std::string>(&pattern.data); key && key->starts_with('$'))
    return bind(key->substr(1));
  if (auto *object = std::get_if<Object>(&pattern.data)) {
    // At the field-map level every key is user data, including "var",
    // "record", "requires" and "min". Only field *types* bind variables.
    if (auto *variable = pattern.find("var"); !recordFields && variable) {
      auto *minimum = pattern.find("min"), *maximum = pattern.find("max");
      if (object->size() != 1 + size_t(pattern.find("requires") != nullptr) +
                                size_t(minimum != nullptr) + size_t(maximum != nullptr))
        throw Error("field", "unexpected generic constraint");
      if (minimum || maximum) {
        if (pattern.find("requires"))
          throw Error("field", "a value bound cannot constrain a type");
        auto *integer = std::get_if<int64_t>(&actual.data);
        if (!integer || (minimum && *integer < minimum->integer()) ||
            (maximum && *integer > maximum->integer()))
          return false;
      }
      if (auto *law = pattern.find("requires")) {
        Type t;
        try {
          t = Type::parse(actual);
        } catch (const Error &) {
          return false;
        }
        if (*law == "total_order" || *law == "TotallyOrdered") {
          if (t.kind() != Type::Kind::Integer)
            return false;
        } else if (*law == "owned") {
          if (!t.owner())
            return false;
        } else if (*law == "copy") {
          if (t.indirect())
            return false;
        } else if (*law == "integer") {
          if (t.kind() != Type::Kind::Integer)
            return false;
        } else
          return false;
      }
      return bind(variable->string());
    }
    auto *obj = std::get_if<Object>(&actual.data);
    if (!obj || obj->size() != object->size())
      return false;
    for (auto &[key, value] : *object) {
      auto *other = actual.find(key);
      if (!other || !unifyPart(value, *other, bindings, !recordFields && key == "record"))
        return false;
    }
    return true;
  }
  if (auto *list = std::get_if<Array>(&pattern.data)) {
    auto *items = std::get_if<Array>(&actual.data);
    if (!items || items->size() != list->size())
      return false;
    for (size_t i = 0; i < list->size(); i++)
      if (!unifyPart((*list)[i], (*items)[i], bindings))
        return false;
    return true;
  }
  return pattern == actual;
}
} // namespace

bool unify(const Value &pattern, const Value &actual, Object &bindings) {
  return unifyPart(pattern, actual, bindings);
}

void Match::reject(std::string code, Value detail, std::string state) {
  if (status == "compatible" || state == "incompatible" ||
      (status == "conditional" && state == "unknown"))
    status = std::move(state);
  Object reason{{"code", std::move(code)}};
  if (!detail.isNull())
    reason["detail"] = std::move(detail);
  reasons.emplace_back(std::move(reason));
}

bool Match::requiresFreshArena() const {
  // A hard upper bound or an evidence policy can depend on a memory
  // theorem even when the caller requests no functional postcondition.
  for (auto key : {"contract", "memory_analysis"})
    if (auto it = checks.find(key); it != checks.end())
      if (auto *scope = it->second.find("scope"); scope && *scope == "fresh_arena")
        return true;
  return false;
}

Object Match::value(bool verbose) const {
  auto out = entry->summary();
  out["status"] = status;
  out["score"] = score;
  out["effects"] = effects;
  out["requires"] = entry->specification->payload.at("requires");
  if (accepted())
    out["compatibility_scope"] =
        checks.contains("contract") ? "checked_contract" : "structural";
  if (!reasons.empty())
    out["reasons"] = reasons;
  if (!substitutions.empty())
    out["bindings"] = substitutions;
  if (!checks.empty())
    out["checks"] = checks;
  if (verbose) {
    out["conditions"] = entry->applicability->payload;
    out["machine"] = machine;
    out["operation_sites"] = sites;
    out["resources"] = resources;
    if (!bounds.isNull())
      out["resource_evidence"] = bounds;
  }
  return out;
}

Match Matcher::evaluate(const Entry &e, const Value &request) const {
  Match m{&e};
  auto interface = e.sig.value();
  if (auto *params = request.find("params");
      params && !unify(*params, interface.at("params"), m.substitutions))
    m.reject("parameter_type_mismatch", interface.at("params"));
  if (auto *output = request.find("output");
      output && !unify(*output, interface.at("result"), m.substitutions))
    m.reject("result_type_mismatch", interface.at("result"));
  if (auto *selector = request.find("generic")) {
    if (!e.instance || e.instance->at("generic") != *selector)
      m.reject("different_generic", *selector);
    else if (auto *bindings = request.find("bindings"))
      for (auto &[key, value] : bindings->object()) {
        auto *actual = e.instance->at("bindings").find(key);
        if (!actual || *actual != value)
          m.reject("generic_binding_mismatch", key);
      }
  }
  m.typeMatches = m.accepted();
  if (!e.direct)
    m.reject("not_a_direct_export", e.package);
  if (request.find("text") && !request.find("id") && !request.find("capability") &&
      !request.find("params") && !request.find("output") && !proofRequested(request))
    m.reject("typed_requirements_needed", {}, "unknown");
  if (!m.accepted())
    return m;
  auto &app = e.applicability->payload;
  const auto &targets = app.at("targets");
  bool specific = includes(targets, architecture(target)) || includes(targets, target.triple);
  if (!specific && !includes(targets, "generic_cpu"))
    m.reject("target_mismatch", targets);
  if (specific)
    ++m.score;
  for (auto &feature : app.at("features").array()) {
    if (!request.find("features") || !includes(request.at("features"), feature))
      m.reject("required_feature", feature);
    else // Lowering currently exposes only baseline target machines.
      m.reject("unverified_target_feature", feature, "unknown");
  }
  auto profile = decode(e.profile(engine).bytes);
  m.machine = profile.at("machine").object();
  m.resources = profile.at("resources").object();
  if (auto *sizes = request.find("sizes")) {
    try {
      m.checks["size_guard"] = sizeGuard(e.sig, *sizes);
    } catch (const Error &error) {
      m.reject("inapplicable_size_domain", diagnostic(error));
      return m;
    }
  }
  auto analysis = analyze(engine, e.subject, request);
  for (auto &[key, bound] : analysis.resources)
    m.resources[key] = std::move(bound);
  m.bounds = std::move(analysis.pin);
  if (needsBounds(request))
    m.checks["resource_analysis"] = m.bounds;
  if (e.sig.effects.memory) {
    if (auto *bytes = request.find("memory_bytes");
        bytes && bytes->unsignedInteger() > memoryBytes)
      m.reject("launcher_memory_limit", memoryBytes);
    if (auto claim = e.contract(engine.view())) {
      auto bound = decode(engine.run("library_resource", *claim).bytes);
      if (bound.find("upper"))
        m.resources["auxiliary_memory"] = std::move(bound);
    }
  }
  m.effects = profile.at("effects").array();
  m.sites = profile.at("sites").array();
  const auto &external = app.at("external");
  if (!external.isNull() && !packages::isNativeABI(external.at("abi")))
    for (auto &effect : external.at("effects").array())
      addUnique(m.effects, effect);
  if (auto *required = request.find("required_effects"))
    for (auto &site : required->array())
      if (std::ranges::find(m.sites, site) == m.sites.end())
        m.reject("missing_operation", site);
  if (auto *allowed = request.find("effects"))
    for (auto &effect : m.effects)
      if (!includes(*allowed, effect))
        m.reject("forbidden_effect", effect);
  permissions(m, *this, request);
  constraints(m, request);
  if (auto *objectives = request.find("objectives")) {
    Object costs;
    for (auto &obj : objectives->array()) {
      auto key = std::string_view(obj.string());
      if (!key.starts_with("minimize_"))
        throw Error("field", "objective must start with minimize_");
      key.remove_prefix(9);
      auto item = m.resources.find(metric(key));
      if (item == m.resources.end())
        throw Error("field", "unknown optimization objective");
      if (key == "graph_operations" || key == "latency") {
        auto n = m.resources.at("graph_operations").at("value").integer();
        costs[obj.string()] = Object{{"basis", "graph_operations_proxy"}, {"value", n}};
        m.score -= n;
      } else {
        costs[obj.string()] = item->second;
        if (item->second.find("upper"))
          m.score += 1 + int64_t(MaxMemoryBytes) -
                     std::min<int64_t>(MaxMemoryBytes, costRank(item->second));
      }
    }
    m.checks["objectives"] = std::move(costs);
  }
  if (m.status == "incompatible" || m.status == "unknown")
    return m;
  auto claim = evaluateClaim(engine, e, request);
  auto state = claim.at("status").string();
  if (state != "compatible")
    m.reject(claim.at("reason").string(), claim, state);
  else if (auto *properties = request.find("properties"))
    claim["verified_properties"] = *properties;
  if (claim.at("reason") != "no_guarantee_requested") {
    // Converting an Object to Value moves its members before an assignment's
    // subscript is evaluated. Determine the scope while the record is intact.
    auto key = claim.contains("obligation") ? "contract" : "domain";
    m.checks[key] = std::move(claim);
  }
  if (m.accepted())
    requireEvidence(m, engine, target, request);
  return m;
}

Entry Entry::read(const Snapshot &snapshot, const Node &impl) {
  auto get = [&](std::string_view field) {
    return &snapshot.at(NodeID::parse(impl.payload.at(field).string()));
  };
  auto subject = get("subject")->id;
  Entry entry{&impl,
              get("capability"),
              get("specification"),
              get("applicability"),
              get("evidence"),
              subject,
              readSignature(snapshot, subject),
              {},
              true};
  if (auto claim = entry.contract(snapshot))
    entry.instance = snapshot.at(*claim).payload.find("instance");
  return entry;
}
bool Entry::refersTo(NodeID id) const {
  for (auto node : {implementation, capability, specification, applicability, evidence})
    if (node->id == id)
      return true;
  return subject == id || includes(evidence->payload.at("obligations"), id.str());
}

Object Entry::summary() const {
  Object fields{{"id", implementation->id.str()},
                {"version", implementation->payload.at("version")},
                {"key", key()},
                {"subject", subject.str()},
                {"package", package},
                {"strategy", implementation->payload.at("strategy")},
                {"capability", capability->id.str()},
                {"specification", specification->id.str()},
                {"applicability", applicability->id.str()},
                {"evidence", evidence->id.str()},
                {"signature", sig.value()},
                {"declared_properties", specification->payload.at("properties")}};
  if (sig.result.kind() == Type::Kind::Result)
    fields["failure"] = "result";
  else if (!sig.failure.empty())
    fields["failure"] = sig.failure;
  if (instance)
    fields["instance"] = *instance;
  return fields;
}

std::optional<NodeID> Entry::contract(const Snapshot &snapshot) const {
  for (const auto &ref : evidence->payload.at("obligations").array()) {
    const auto &node = snapshot.at(NodeID::parse(ref.string()));
    if (node.kind == NodeKind::Contract &&
        node.payload.at("contract").at("requires") == specification->payload.at("requires") &&
        node.payload.at("contract").at("ensures") == specification->payload.at("ensures"))
      return node.id;
  }
  return {};
}

std::string method(const Node &obligation) {
  return obligation.kind == NodeKind::Contract ? "formal_proof"
         : obligation.payload.find("suite")    ? obligation.payload.at("suite").string()
                                               : "unit";
}

} // namespace graphc::library
