#include "../Library/Generics.h"
#include "Composition.h"
#include <algorithm>

namespace graphc::api::stdlib {
namespace {
bool selects(const Entry &prototype, NodeID family, const Value &request) {
  if (auto *key = request.find("capability");
      key && *key != prototype.key() && *key != prototype.capability->id.str())
    return false;
  return !request.find("generic") || id(request, "generic") == family;
}

Value theorem(Engine &engine, NodeID family) {
  auto proof = engine.run("generic_theorem", family);
  return Object{{"query", proof.identity.hex()},
                {"key", proof.inputs.hex()},
                {"artifact", proof.output.hex()},
                {"derivation", decode(proof.bytes)}};
}

// Inference only enumerates possible types. No call is selected here. The
// usual typed matcher, contract verifier and transaction planner run on the
// resulting overlay. Only selected definitions can enter a proposed edit.
struct Expansion {
  Catalog &catalog;
  Transaction scratch;
  std::map<NodeID, Array> additions;
  Array excluded;
  bool truncated = false;
  static constexpr size_t MaxInstances = 16, MaxShapes = 32;

  explicit Expansion(Catalog &catalog)
      : catalog(catalog),
        scratch(catalog.draft ? catalog.draft->fork()
                              : catalog.store.scratch(catalog.engine.view())) {}

  bool existing(const Entry &prototype, const Signature &signature) const {
    // The catalog can already contain the very same monomorphization
    // (notably i32/i64 sorting). Never hide a distinct implementation.
    auto &index = *catalog.index;
    for (auto number : index.byKey.at(prototype.key())) {
      auto &other = index.entries[number];
      if (!other.direct || other.instance || other.sig != signature)
        continue;
      if (other.subject == prototype.subject)
        return true;
      auto &a = other.specification->payload, &b = prototype.specification->payload;
      if (other.implementation->payload.at("strategy") ==
              prototype.implementation->payload.at("strategy") &&
          other.applicability->payload == prototype.applicability->payload &&
          a.at("requires") == b.at("requires") && a.at("ensures") == b.at("ensures") &&
          a.at("properties") == b.at("properties") &&
          index.view.at(other.subject).payload.at("body") ==
              index.view.at(prototype.subject).payload.at("body"))
        return true;
    }
    return false;
  }

  void add(NodeID subject, const Node &family, const Object &bindings) {
    if (additions.contains(subject))
      return;
    if (additions.size() == MaxInstances) {
      truncated = true;
      return;
    }
    auto nodes = library::instantiate(catalog.index->view, family, bindings);
    // Check every collision before exposing even the first node.
    for (auto &node : nodes)
      if (auto *prev = scratch.find(node.id); prev && prev->revision != node.revision)
        throw Error("conflict", "generic binding already has a different revision",
                    node.id.str());
    Array changes;
    for (auto &node : nodes)
      if (!scratch.find(node.id)) {
        scratch.putExact(node);
        changes.emplace_back(creation(node));
      }
    if (!changes.empty())
      additions.emplace(subject, std::move(changes));
  }

  std::vector<Signature> infer(const Value &request, bool wiring = false) {
    std::vector<Signature> signatures;
    if ((request.find("id") && !request.find("generic")) ||
        (!request.find("params") && !request.find("bindings") && !request.find("generic")))
      return signatures;
    auto &index = *catalog.index;
    if (auto *key = request.find("generic");
        key && !index.families.contains(id(request, "generic")) && excluded.size() < 8)
      excluded.emplace_back(Object{{"generic", *key}, {"reason", "unavailable_generic"}});
    for (auto &[key, offset] : index.families) {
      auto &prototype = index.entries[offset];
      if (!selects(prototype, key, request))
        continue;
      auto &node = index.view.at(key);
      try {
        library::Family family(node.payload);
        auto criteria = request.object();
        if (wiring) {
          auto types = request.at("params").array();
          if (types.size() != family.inputs.size())
            continue;
          for (size_t i = 0; i < types.size(); ++i)
            if (family.inputs[i] == library::Role::View) {
              auto source = Type::parse(types[i]);
              if (source.owner())
                types[i] = source.readType().value();
            }
          criteria["params"] = std::move(types);
        }
        auto bindings = family.infer(criteria);
        if (!bindings) {
          if (request.find("generic"))
            throw Error("generic", "incomplete or inconsistent type and size bindings");
          continue;
        }
        auto sig = family.signature(*bindings);
        if (!request.find("generic") && existing(prototype, sig))
          continue;
        add(library::instanceSubject(key, *bindings), node, *bindings);
        signatures.emplace_back(std::move(sig));
      } catch (const Error &error) {
        if (error.code == "cache_miss")
          throw;
        if (excluded.size() < 8 &&
            (request.find("generic") || error.code == "generic" || error.code == "conflict"))
          excluded.emplace_back(
              Object{{"generic", key.str()}, {"reason", diagnostic(error)}});
      }
    }
    return signatures;
  }

  void plan(const Value &request) {
    std::vector<library::Flow> shapes{library::Flow(request)};
    for (auto &step : request.at("steps").array()) {
      auto entries = catalog.lookup(step);
      std::vector<library::Flow> next;
      for (auto &prior : shapes) {
        if (next.size() == MaxShapes) {
          truncated = true;
          break;
        }
        try {
          auto criteria = step.object();
          criteria["params"] = prior.argumentTypes(step);
          auto inferred = infer(criteria, true);
          std::set<std::string> seen;
          auto extend = [&](const Signature &sig) {
            if (next.size() == MaxShapes) {
              truncated = true;
              return;
            }
            if (!prior.accepts(step, sig))
              return;
            Object substitutions;
            if (auto *out = step.find("output");
                out && !unify(*out, sig.result.value(), substitutions))
              return;
            if (!seen.insert(encode(sig.result.value())).second)
              return;
            auto shape = prior;
            shape.append(step, {}, sig);
            next.emplace_back(std::move(shape));
          };
          for (auto &sig : inferred)
            extend(sig);
          for (auto *entry : entries)
            if (entry->direct)
              extend(entry->sig);
        } catch (const Error &error) {
          if (error.code != "composition")
            throw;
        }
      }
      shapes = std::move(next);
    }
  }

  void finish(Object &result) {
    if (truncated)
      result["instantiation_limit"] = true;
    if (!excluded.empty() && (!result.contains("entry") || result.at("entry").isNull()))
      result["excluded_generics"] = std::move(excluded);
    if (additions.empty())
      return;
    if (!result.contains("steps")) {
      Array candidates;
      for (auto &[subject, changes] : additions)
        candidates.emplace_back(subject.str());
      result["prospective_subjects"] = std::move(candidates);
      return;
    }
    Array changes, selected;
    for (const auto &step : result.at("steps").array()) {
      auto item = additions.extract(id(step, "subject"));
      if (!item)
        continue;
      auto &batch = item.mapped();
      changes.insert(changes.end(), batch.begin(), batch.end());
      selected.emplace_back(
          Object{{"subject", step.at("subject")}, {"instance", step.at("instance")}});
    }
    if (selected.empty())
      return;
    auto &wrapper = result.at("changes").array();
    changes.insert(changes.end(), wrapper.begin(), wrapper.end());
    result["changes"] = std::move(changes);
    result["instantiations"] = std::move(selected);
  }
};
} // namespace

Value Catalog::specialize(std::string_view op, const Value &args, const Value &request) {
  if (request.find("resolution") || op == "get_counterexamples" ||
      op == "compare_implementations" ||
      (!request.find("steps") && !request.find("params") && !request.find("generic")) ||
      (index->families.empty() && !request.find("generic")))
    return dispatch(op, args, request);
  Expansion expansion(*this);
  if (request.find("steps"))
    expansion.plan(request);
  else
    expansion.infer(request);
  Object result;
  if (expansion.additions.empty()) {
    result = dispatch(op, args, request).object();
  } else {
    Catalog next(store, options, expansion.scratch.preview(),
                 draft ? &expansion.scratch : nullptr);
    result = next.dispatch(op, args, request).object();
    engine.includeStatistics(next.engine);
    for (auto &[triple, worker] : next.cross)
      onTarget(Target::forTriple(triple, options.target.optimization))
          .includeStatistics(*worker);
  }
  expansion.finish(result);
  return result;
}

Value Catalog::generics(const Value &request, const Value &args) {
  for (auto &[field, value] : request.object())
    if (field != "id" && field != "capability" && field != "generic")
      throw Error("field", "get_generics accepts id, capability or generic");
  Page page(args);
  for (auto &[family, offset] : index->families) {
    auto &e = index->entries[offset];
    if (!selects(e, family, request) ||
        (request.find("id") && id(request) != family && !e.refersTo(id(request))))
      continue;
    page.append([&]() -> Value {
      auto &node = index->view.at(family);
      auto &data = node.payload;
      Object item{{"id", family.str()},
                  {"key", e.key()},
                  {"revision", node.revision.hex()},
                  {"version", data.at("version")},
                  {"parameters", data.at("parameters")},
                  {"interface", data.at("interface")},
                  {"implementation", data.at("implementation")},
                  {"contract", data.at("contract")},
                  {"strategy", e.implementation->payload.at("strategy")}};
      if (flag(args, "verbose"))
        item["example"] = data.at("example");
      try {
        item["proof"] = theorem(engine, family);
        item["status"] = "proven";
      } catch (const Error &error) {
        if (error.code == "cache_miss")
          throw;
        item["status"] = "unknown";
        item["reason"] = diagnostic(error);
      }
      return item;
    });
  }
  return std::move(page).finish();
}

Value Catalog::generalize(const Value &request) {
  if (!draft)
    throw Error("view", "generalization requires a branch or transaction");
  if (request.object().size() != 2 || !request.find("id") || !request.find("declaration"))
    throw Error("field", "expected an implementation id and generic declaration");
  auto failed = [](std::string code, Value detail = {}) -> Value {
    auto result = blocked(std::move(code), std::move(detail));
    result["accepted"] = false;
    return result;
  };
  auto candidates = lookup(request);
  if (candidates.size() != 1 || !candidates.front()->package.empty() ||
      candidates.front()->instance)
    return failed("expected_local_representative");
  const auto &prototype = *candidates.front();
  auto contract = prototype.contract(index->view);
  if (!contract)
    return failed("formal_contract_required");
  try {
    auto family =
        library::generic(*prototype.implementation, *contract, request.at("declaration"));
    auto scratch = draft->fork();
    Array changes;
    if (auto *prev = scratch.find(family.id)) {
      if (prev->revision != family.revision)
        return failed("protected_binding_conflict", family.id.str());
    } else {
      scratch.putExact(family);
      changes.emplace_back(creation(family));
    }
    // Require a valid example on the representative as well as a
    // parametric proof. The example is empirical and never a premise.
    library::Family schema(family.payload);
    Object carrier{{"T", "i64"}};
    if (schema.sized)
      carrier["N"] = schema.parameters.at("N").at("max");
    auto fixture = schema.sample(carrier).object();
    fixture["subject"] = prototype.subject.str();
    auto unit = testNode(NodeID::named(family.id.str() + "/example"), fixture);
    if (auto *old = scratch.find(unit.id)) {
      if (old->revision != unit.revision)
        return failed("protected_binding_conflict", unit.id.str());
    } else {
      scratch.putExact(unit);
      changes.emplace_back(creation(unit));
    }
    Catalog next(store, options, scratch.preview(), &scratch);
    auto proof = theorem(next.engine, family.id);
    auto sample = checkObligation(next.engine, unit.id);
    if (sample.status != Status::Passed) {
      engine.includeStatistics(next.engine);
      return failed("example_failed", sample.value());
    }
    auto checked = verify(next.engine, options.policy, options.jobs);
    engine.includeStatistics(next.engine);
    if (!checked.ok())
      return failed("publication_policy", checked.value(next.engine));
    return Object{{"status", "compatible"},
                  {"accepted", true},
                  {"authority", "specification"},
                  {"authorized", options.access == Access::Specification},
                  {"generic", family.id.str()},
                  {"example", sample.value()},
                  {"proof", proof},
                  {"changes", std::move(changes)},
                  {"obligations", Array{}}};
  } catch (const Error &error) {
    if (error.code == "cache_miss")
      throw;
    return failed("unestablished_parameterization", diagnostic(error));
  }
}
} // namespace graphc::api::stdlib
