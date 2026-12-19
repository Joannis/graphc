#include "Dataflow.h"
#include <algorithm>

namespace graphc::library {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("composition", std::move(message));
}

// The wiring language is deliberately smaller than the expression language.
// In particular a source cannot call a body, copy an owner or hide an effect.
void validateSource(const Value &source, size_t params, size_t prior, unsigned depth = 0) {
  const auto &parts = source.array();
  require(!parts.empty(), "empty value source");
  if (parts.front() == "field" && parts.size() == 3 && depth < MaxTypeDepth) {
    require(Type::validLabel(parts[2].string()), "invalid field label");
    validateSource(parts[1], params, prior, depth + 1);
    return;
  }
  if (parts.front() == "literal" && parts.size() == 3) {
    auto t = Type::parse(parts[1]);
    require(!t.indirect() && t.value() == parts[1], "expected an inline literal type");
    t.validate(parts[2]);
    return;
  }
  require(parts.size() == 2 && (parts.front() == "arg" || parts.front() == "step"),
          "expected an argument, prior step, field or literal");
  require(parts[1].unsignedInteger() < (parts.front() == "arg" ? params : prior),
          "value source is outside the preceding scope");
}

bool canPass(const Type &source, const Type &target) {
  return source == target || (source.owner() && source.readType() == target);
}

void mergeItems(Object &out, const std::string &key, const Value &list) {
  auto &slot = out.try_emplace(key, Array{}).first->second;
  auto &items = std::get<Array>(slot.data);
  for (auto &item : list.array())
    if (std::ranges::find(items, item) == items.end())
      items.push_back(item);
}
} // namespace

bool usesSubplans(const Value &request) {
  auto *steps = request.find("steps");
  return steps && std::ranges::any_of(steps->array(), [](auto &step) {
           return step.find("subplan") != nullptr;
         });
}

Array normalizeSteps(const Value &request) {
  require(request.find("params") && request.find("output") && !request.find("id") &&
              !request.find("capability") && !request.find("generic") && !request.find("via"),
          "steps require params and output, with selectors in each step");
  auto count = request.at("params").array().size();
  auto depth = request.find("depth") ? request.at("depth").unsignedInteger() : 8;
  auto &steps = request.at("steps").array();
  require(depth && depth <= 8 && !steps.empty() && steps.size() <= depth,
          "expected one to eight calls within the depth bound");
  Flow flow(request);
  auto lastScope = flow.resultStep + 1;
  Array normalized;
  for (const auto &step : steps) {
    auto criteria = step.object();
    Object recovery;
    auto prior = normalized.size();
    if (request.find("recovery")) {
      auto *scope = step.find("cleanup_for");
      require(bool(scope) == (prior > flow.resultStep),
              "cleanup calls must follow the selected result");
      if (scope) {
        require(scope->unsignedInteger() < lastScope && !step.find("when"),
                "cleanup needs an unconditional call in reverse scope order");
        lastScope = scope->unsignedInteger();
        prior = lastScope + 1;
      }
      for (auto key : {"cleanup_for", "expect", "error"})
        if (auto *value = step.find(key)) {
          recovery[key] = *value;
          criteria.erase(key);
        }
    }
    auto *subplan = step.find("subplan");
    if (subplan) {
      require(!request.find("result_step") && !request.find("recovery") && step.find("id") &&
                  subplan->object().size() == 2,
              "a subplan needs a fixed implementation and a resolution pin");
      NodeID::parse(subplan->at("id").string());
      Digest::parse(subplan->at("revision").string());
      criteria.erase("subplan");
    }
    const auto &args = step.at("args");
    require(args.array().size() <= MaxParameters, "too many inputs for a scheduled call");
    for (auto &arg : args.array())
      validateSource(arg, count, prior);
    criteria.erase("args");
    auto *when = step.find("when"), *other = step.find("otherwise");
    require(bool(when) == bool(other), "when and otherwise must be supplied together");
    if (when) {
      validateSource(*when, count, normalized.size());
      validateSource(*other, count, normalized.size());
      criteria.erase("when");
      criteria.erase("otherwise");
    }
    for (const auto &[key, value] : criteria)
      require(key == "id" || key == "capability" || key == "generic" || key == "bindings" ||
                  key == "output" || key == "params" || key == "ensures" ||
                  key == "properties" || key == "constraints" || key == "evidence" ||
                  key == "evidence_policy" || key == "required_effects",
              "unexpected stage requirement: " + key);
    auto fields = normalize(criteria, "find").object();
    fields.merge(recovery);
    fields["args"] = args;
    if (subplan)
      fields["subplan"] = *subplan;
    if (when) {
      fields["when"] = *when;
      fields["otherwise"] = *other;
    }
    normalized.emplace_back(std::move(fields));
  }
  return normalized;
}

Value stepRequirements(const Value &request, size_t index, const Entry &entry) {
  auto common = stageRequirements(request);
  auto &step = request.at("steps").array().at(index);
  // A candidate only offers its own domain here. The wrapper theorem must
  // prove that every *reached* call falls within the offered domain.
  common["requires"] = entry.specification->payload.at("requires");
  for (auto &[key, value] : step.object()) {
    if (key == "args" || key == "subplan" || key == "when" || key == "otherwise" ||
        key == "cleanup_for" || key == "expect" || key == "error")
      continue;
    if (key == "evidence") {
      mergeItems(common, key, value);
    } else if (key == "constraints") {
      auto &target = common.try_emplace(key, Object{}).first->second;
      auto &fields = std::get<Object>(target.data);
      for (auto &[k, v] : value.object()) {
        auto [it, inserted] = fields.emplace(k, v);
        if (!inserted && it->second != v) {
          require(std::holds_alternative<int64_t>(v.data) &&
                      std::holds_alternative<int64_t>(it->second.data) &&
                      k != "precision_bits" && k != "width_bits",
                  "conflicting global and stage constraint: " + k);
          it->second = std::min(v.integer(), it->second.integer());
        }
      }
    } else {
      common[key] = value;
    }
  }
  deferBounds(common);
  return common;
}

bool flowRequiresProof(const Value &request, std::span<const Match> calls) {
  return proofRequested(request) || request.find("requires") ||
         std::ranges::any_of(calls, [](const Match &m) {
           return m.entry->specification->payload.at("requires") != true;
         });
}

Flow::Flow(const Value &request) : recovering(request.find("recovery") != nullptr) {
  auto count = request.at("steps").array().size();
  require(count != 0, "expected a nonempty schedule");
  auto *selected = request.find("result_step");
  resultStep = selected ? selected->unsignedInteger() : count - 1;
  require(resultStep < count, "result_step is outside the schedule");
  signature = Signature::parse(Object{{"params", request.at("params")}, {"result", "i64"}});
  require(signature.value().at("params") == request.at("params"),
          "use concrete input types for a dataflow plan");
  signature.effects.memory = signature.hasCollections();
  if (recovering) {
    signature.result = Type::parse(request.at("output"));
    require(signature.result.kind() == Type::Kind::Result &&
                signature.result.value() == request.at("output"),
            "recovery requires a concrete Result output");
  }
}

Flow::Source Flow::source(const Value &ref, size_t depth) const {
  auto &a = ref.array();
  if (a[0] == "arg")
    return {signature.parameters.at(a[1].unsignedInteger()), ref};
  if (a[0] == "step") {
    auto index = a[1].unsignedInteger();
    auto type = results.at(index);
    Value local = Array{"local", depth - index - 1};
    if (recovering && type.kind() == Type::Kind::Result)
      return {type.part(0), Array{"unwrap", std::move(local)}};
    return {type, std::move(local)};
  }
  if (a[0] == "field") {
    auto base = source(a[1], depth);
    if (base.type.kind() != Type::Kind::Record || base.type.boxed() ||
        std::ranges::find(base.type.labels(), a[2].string()) == base.type.labels().end())
      throw Error("composition", "field source requires an inline record with that field");
    return {base.type.part(base.type.index(a[2].string())),
            Array{"field", std::move(base.expression), a[2]}};
  }
  return {Type::parse(a[1]), ref};
}

Array Flow::argumentTypes(const Value &step) const {
  Array types;
  for (const auto &arg : step.at("args").array())
    types.emplace_back(source(arg).type.value());
  return types;
}

bool Flow::accepts(const Value &step, const Signature &callee) const {
  if (recovering && results.size() == resultStep) {
    const auto &result = callee.result;
    if ((result.kind() == Type::Kind::Result ? result.part(0) : result) !=
        signature.result.part(0))
      return false;
  }
  auto &args = step.at("args").array();
  if (args.size() != callee.parameters.size())
    return false;
  for (size_t j = 0; j < args.size(); ++j)
    if (!canPass(source(args[j]).type, callee.parameters[j]))
      return false;
  if (auto *when = step.find("when"))
    return source(*when).type == Type::Bool &&
           source(step.at("otherwise")).type == callee.result;
  return true;
}

void Flow::append(const Value &step, NodeID subject, const Signature &callee) {
  require(accepts(step, callee), "incompatible scheduled call");
  // A deferred call sees exactly the acquisition prefix and the saved
  // result of the protected region. Its input cannot name later locals.
  auto *scope = step.find("cleanup_for");
  size_t depth = scope ? scope->unsignedInteger() + 2 : results.size();
  auto wire = [&](const Value &ref, const Type &parameter, Value port) {
    auto [type, value] = source(ref, depth);
    const char *transfer = "copy";
    if (type != parameter) {
      transfer = "borrow";
      value = Array{"borrow", std::move(value)};
    } else if (type.owner()) {
      transfer = "move";
      value = Array{"move", std::move(value)};
    } else if (type.borrowed()) {
      transfer = type.kind() == Type::Kind::Mut ? "exclusive" : "borrow";
    }
    links.emplace_back(Object{{"source", ref},
                              {"step", results.size()},
                              {"port", std::move(port)},
                              {"transfer", transfer},
                              {"type", parameter.value()}});
    return value;
  };
  Array call{"call", subject.str()};
  for (size_t i = 0; i < callee.parameters.size(); ++i)
    call.emplace_back(wire(step.at("args").array()[i], callee.parameters[i], i));
  if (auto *when = step.find("when")) {
    auto condition = wire(*when, Type::Bool, "when");
    auto other = wire(step.at("otherwise"), callee.result, "otherwise");
    call = Array{"if", std::move(condition), std::move(call), std::move(other)};
  }
  calls.emplace_back(std::move(call));
  if (!recovering && results.size() == resultStep) {
    signature.result = callee.result;
    signature.failure = callee.failure;
  }
  results.push_back(callee.result);
  signature.effects.memory |= callee.effects.memory;
  signature.effects.input |= callee.effects.input;
  signature.effects.output |= callee.effects.output;
  for (const auto &[name, abi] : callee.capabilities) {
    auto [it, inserted] = signature.capabilities.emplace(name, abi);
    require(inserted || it->second == abi, "incompatible provider interfaces for " + name);
  }
  require(signature.capabilities.size() <= MaxCapabilities, "too many provider interfaces");
}

Node Flow::finish(NodeID entry, const Value &request) && {
  if (recovering)
    return makeFunction(
        entry, signature,
        recoveryBody(request, signature.result, std::move(calls), results, resultStep));
  // Keep the selected value live across the suffix. The ordinary type and
  // lifetime checks reject a move or a release that invalidates this use.
  auto count = calls.size();
  Value body;
  if (resultStep == count - 1) {
    body = std::move(calls[--count]);
  } else {
    body = Array{"local", count - 1 - resultStep};
    if (signature.result.owner())
      body = Array{"move", std::move(body)};
  }
  for (size_t i = count; i > 0; --i)
    body = Array{"let", std::move(calls[i - 1]), std::move(body)};
  return makeFunction(entry, signature, std::move(body));
}

Node dataflow(const Snapshot &snapshot, NodeID entry, std::span<const NodeID> subjects,
              const Value &request) {
  auto steps = normalizeSteps(request);
  require(steps == request.at("steps").array() && steps.size() == subjects.size(),
          "expected one canonical wiring description per step");
  Flow flow(request);
  Object bindings;
  for (size_t i = 0; i < subjects.size(); ++i) {
    require(entry != subjects[i], "recursive dataflow plan");
    auto sig = readSignature(snapshot, subjects[i]);
    for (auto field : {"params", "output"})
      if (auto *pattern = steps[i].find(field))
        require(
            unify(*pattern,
                  sig.value().at(field == std::string_view("params") ? "params" : "result"),
                  bindings),
            "inconsistent stage type binding");
    flow.append(steps[i], subjects[i], sig);
  }
  require(unify(request.at("output"), flow.signature.result.value(), bindings),
          "inconsistent dataflow result type");
  if (flow.signature.effects.memory)
    if (auto *allowed = request.find("effects"))
      require(std::ranges::find(allowed->array(), Value("memory.read")) !=
                  allowed->array().end(),
              "dataflow inputs require memory.read");
  return std::move(flow).finish(entry, request);
}
} // namespace graphc::library
