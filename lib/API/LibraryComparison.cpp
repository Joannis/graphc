#include "Library.h"
#include <algorithm>
#include <set>

namespace graphc::api::stdlib {
namespace {
struct Version {
  Catalog &catalog;
  const Entry &entry;
  const Snapshot &view() const { return catalog.engine.view(); }

  static Version select(Catalog &catalog, const Value &id) {
    auto refs = catalog.lookup(Object{{"id", id}});
    if (refs.size() != 1)
      throw Error("library", "expected a unique implementation", id.string());
    return {catalog, *refs.front()};
  }

  Object describe() const {
    return {{"snapshot", view().digest().hex()},
            {"id", entry.implementation->id.str()},
            {"version", entry.implementation->payload.at("version")},
            {"specification", entry.specification->revision.hex()},
            {"binding",
             catalog.engine.run("library_binding", entry.implementation->id).output.hex()}};
  }

  Object satisfies(const Version &other, const Value &request) const {
    if (entry.sig.value() != other.entry.sig.value())
      return {{"status", "incompatible"}, {"reason", "signature_mismatch"}};
    const auto &spec = other.entry.specification->payload;
    if (spec.at("ensures").isNull())
      return {{"status", "unknown"}, {"reason", "no_reference_postcondition"}};
    auto profile = decode(other.entry.profile(other.catalog.engine).bytes);
    auto effects = profile.at("effects").array();
    const auto &boundary = other.entry.applicability->payload.at("external");
    if (!boundary.isNull()) {
      if (auto *declared = boundary.find("effects"))
        for (auto &effect : declared->array())
          effects.emplace_back(effect);
      if (entry.applicability->payload.at("external") != boundary)
        return {{"status", "conditional"}, {"reason", "changed_provider_assumptions"}};
    }
    Object required{{"requires", spec.at("requires")},
                    {"ensures", spec.at("ensures")},
                    {"properties", spec.at("properties")},
                    {"constraints",
                     Object{{"numeric", other.entry.applicability->payload.at("numeric")}}},
                    {"effects", std::move(effects)}};
    for (auto key : {"target", "features", "external", "trust_external"})
      if (auto *value = request.find(key))
        required[key] = *value;
    auto match = catalog.evaluate(entry, required);
    // Retain every reference requirement, including variant restrictions
    // such as stability for indistinguishable scalar keys. A separate check
    // may add stronger consumer requirements. Evaluate these in the actual
    // domain so a conditional match cannot short-circuit evidence checks.
    if (match.accepted()) {
      auto consumer = request.object();
      consumer.try_emplace("requires", spec.at("requires"));
      auto extra = catalog.evaluate(entry, consumer);
      if (!extra.accepted())
        return extra.value(true);
      if (!extra.checks.empty())
        match.checks["consumer"] = std::move(extra.checks);
    }
    return match.value(true);
  }

  std::string establishes(const std::string &property) const {
    auto check =
        evaluateClaim(catalog.engine, entry,
                      Object{{"requires", entry.specification->payload.at("requires")},
                             {"properties", Array{property}}});
    return check.at("status").string();
  }
};

Object history(const Version &old, const Version &next) {
  std::set<std::string> laws;
  for (auto *ref : {&old, &next})
    for (auto &prop : ref->entry.specification->payload.at("properties").array())
      laws.insert(prop.string());
  Array preserved, stronger, weaker, unknown;
  for (const auto &name : laws) {
    auto a = old.establishes(name), b = next.establishes(name);
    if (a == "compatible" && b == a)
      preserved.emplace_back(name);
    else if (a == "incompatible" && b == "compatible")
      stronger.emplace_back(name);
    else if (a == "compatible" && b == "incompatible")
      weaker.emplace_back(name);
    else
      unknown.emplace_back(name);
  }
  return {{"preserved", std::move(preserved)},
          {"strengthened", std::move(stronger)},
          {"weakened", std::move(weaker)},
          {"unknown", std::move(unknown)}};
}

// Reuse the same evidence inspections as graph.evidence. No test is
// launched to infer whether a consumer would still have a cache hit.
Object consumers(const Version &before, const Version &after) {
  std::set<NodeID> visited{before.entry.subject};
  std::vector<NodeID> pending{before.entry.subject};
  Array callers;
  for (size_t i = 0; i < pending.size(); ++i)
    for (auto edge : before.view().incoming(pending[i])) {
      if (edge.kind != DependencyKind::Implementation ||
          before.view().at(edge.target).kind != NodeKind::Function ||
          !visited.insert(edge.target).second)
        continue;
      pending.push_back(edge.target);
      if (callers.size() < 100)
        callers.emplace_back(edge.target.str());
    }
  auto &options = before.catalog.options;
  Engine previous(before.catalog.store, before.view(), CacheMode::Inspect);
  Engine current(after.catalog.store, after.view(), CacheMode::Inspect);
  for (auto *engine : {&previous, &current})
    registerVerification(*engine, options.target, options.runner, options.solver);
  Array invalidated, reusable, rewiring;
  size_t inspected = 0;
  bool truncated = false;
  for (auto subject : pending) {
    if (inspected >= 256) {
      truncated = true;
      break;
    }
    for (auto obligation : obligationsFor(before.view(), subject)) {
      if (inspected >= 256) {
        truncated = true;
        break;
      }
      ++inspected;
      auto old = cachedEvidence(previous, obligation);
      if (!old)
        continue;
      // A replacement with a different function UUID would require the
      // callers to be rewired. Predict no evidence reuse across that edit.
      if (before.entry.subject != after.entry.subject) {
        rewiring.emplace_back(obligation.str());
        continue;
      }
      auto fresh = cachedEvidence(current, obligation);
      if (fresh && fresh->key == old->key)
        reusable.emplace_back(obligation.str());
      else
        invalidated.emplace_back(obligation.str());
    }
  }
  return {{"affected_consumers", std::move(callers)},
          {"consumer_count", pending.size() - 1},
          {"review_after_rewiring", std::move(rewiring)},
          {"reusable_evidence", std::move(reusable)},
          {"invalidated_evidence", std::move(invalidated)},
          {"truncated", truncated || pending.size() > 101}};
}
} // namespace

Value compare(Catalog &catalog, const Value &request) {
  auto &ids = request.at("ids").array();
  if (ids.size() != 2)
    throw Error("field", "expected two implementation ids");
  std::unique_ptr<Catalog> old;
  if (auto *from = request.find("from"))
    old = std::make_unique<Catalog>(catalog.store, catalog.options,
                                    catalog.store.snapshot(from->integer()), nullptr);
  auto before = Version::select(old ? *old : catalog, ids[0]);
  auto after = Version::select(catalog, ids[1]);
  auto forward = after.satisfies(before, request);
  auto reverse = before.satisfies(after, request);
  bool preserved = forward.at("status") == "compatible";
  bool backward = reverse.at("status") == "compatible";
  auto previous = before.describe(), current = after.describe();
  Object result = consumers(before, after);
  result["replacement"] = forward;
  result["reverse"] = reverse;
  result["relation"] = preserved ? (backward ? "equivalent" : "preserves")
                                 : (backward ? "reverse_only" : "unresolved");
  result["assumptions_changed"] =
      before.entry.specification->payload.at("requires") !=
          after.entry.specification->payload.at("requires") ||
      before.entry.applicability->revision != after.entry.applicability->revision;
  result["implementation_evidence_changed"] = previous.at("binding") != current.at("binding");
  result["before"] = std::move(previous);
  result["after"] = std::move(current);
  result["guarantees"] = history(before, after);
  if (old)
    result["previous_stats"] = statistics(old->engine);
  return result;
}
} // namespace graphc::api::stdlib
