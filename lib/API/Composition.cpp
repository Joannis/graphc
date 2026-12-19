#include "Composition.h"
#include "graphc/Packages/Native.h"
#include <algorithm>
#include <set>

namespace graphc::api::stdlib {
Object blocked(std::string code, Value detail, std::string status) {
  return {{"status", status},
          {"changes", Array{}},
          {"entry", {}},
          {"obligations",
           Array{Object{{"code", std::move(code)}, {"detail", std::move(detail)}}}}};
}

// A caller may require proof evidence without specifying any result law.
// The wrapper can then prove safety, but its stages' postconditions are
// not themselves an end-to-end guarantee. Use the same rule on replay.
static std::string_view wrapperScope(const Signature &sig, const Value &request,
                                     bool hasTheorem) {
  if (!hasTheorem)
    return "structural";
  auto post = postcondition(sig, request);
  if (!post)
    return "unknown";
  return *post == true ? "safety" : "checked_contract";
}

// Derive the outstanding obligations from the checked selection, even
// when the caller supplied only a manifest UUID and revision. A valid pin
// does not establish a provider's promises or a missing wrapper property.
static Object wrapperDetails(const Snapshot &view, const Node &manifest, const Signature &sig,
                             std::string_view scope, const EvidencePolicy &policy,
                             const Target &target, const Object *bounds) {
  const auto &data = manifest.payload;
  const auto &request = data.at("request");
  auto entry = id(data, "entry");
  Array obligations;
  std::set<NodeID> foreign;
  bool checkedResources = false;
  if (!sig.capabilities.empty() || !target.isNative()) {
    bool inspectUnused = request.find("result_step") && !request.find("recovery");
    auto used =
        inspectUnused
            ? library::consumedResults(request, request.at("result_step").unsignedInteger())
            : std::set<size_t>{};
    const auto &steps = data.at("steps").array();
    for (size_t i = 0; i < steps.size(); ++i) {
      auto e = Entry::read(view, view.at(id(steps[i], "implementation")));
      if (!e.sig.capabilities.empty()) {
        auto &external = e.applicability->payload.at("external");
        bool native = packages::isNativeABI(external.at("abi"));
        obligations.emplace_back(
            Object{{"code", native ? "native_assumptions" : "provider_assumptions"},
                   {"step", i},
                   {"assumptions", external.at("assumptions")}});
        if (inspectUnused && !used.contains(i))
          obligations.emplace_back(Object{{"code", "unused_external_result"}, {"step", i}});
        if (native && (request.at("external") == "native" || request.find("result_step")))
          checkedResources |= library::requiresLifetimeCheck(e, request);
        if (native && request.at("external") == "native") {
          Object link{{"code", "operator_link_required"},
                      {"step", i},
                      {"capabilities", capabilityTable(e.sig.capabilities)}};
          if (auto *options = external.find("options"))
            link["options"] = *options;
          obligations.emplace_back(std::move(link));
        }
      }
      if (e.instance && !target.isNative())
        foreign.insert(e.subject);
    }
  }
  if (scope != "checked_contract")
    obligations.emplace_back(Object{{"code", "end_to_end_behavior_unproved"}});
  auto selected = policy.subjects().find(entry);
  if (policy.global().contains(Requirement::Unit) ||
      (selected != policy.subjects().end() && selected->second.contains(Requirement::Unit))) {
    auto unit = [&](NodeID ref) {
      const auto &node = view.at(ref);
      return node.kind == NodeKind::Test && node.payload.at("subject") == entry.str() &&
             method(node) == "unit";
    };
    if (std::ranges::none_of(obligationsFor(view, entry), unit))
      obligations.emplace_back(Object{{"code", "wrapper_test_required"}});
  }
  auto fits = [&](std::string key, uint64_t limit) {
    auto *upper = bounds ? bounds->at(key).find("upper") : nullptr;
    return upper && upper->unsignedInteger() <= limit;
  };
  auto *budget = request.find("memory_bytes");
  if (sig.effects.memory && !fits("auxiliary_memory", budget ? budget->unsignedInteger() : 0))
    obligations.emplace_back(Object{{"code", "shared_arena_budget"}});
  if (sig.effects.output && !fits("output_bytes", MaxOutputBytes))
    obligations.emplace_back(Object{{"code", "aggregate_output_capacity"}});
  for (auto subject : foreign)
    obligations.emplace_back(
        Object{{"code", "target_fixture_unverified"}, {"subject", subject.str()}});
  Object result{{"compatibility_scope", scope}, {"obligations", std::move(obligations)}};
  if (auto *step = request.find("result_step"))
    result["result_step"] = *step;
  if (checkedResources)
    result["package_resources_checked"] = true;
  Object domain;
  for (auto key : {"requires", "sizes", "memory_bytes"})
    if (auto *value = request.find(key); value && *value != true)
      domain[key] = *value;
  if (!domain.empty())
    result["domain"] = std::move(domain);
  return result;
}

static Value replay(Catalog &catalog, const Value &request) {
  if (request.object().size() != 1)
    throw Error("field", "a pinned resolution is exclusive with reselection inputs");
  const auto &ref = request.at("resolution");
  const auto &manifest = catalog.engine.view().at(id(ref));
  if (!library::isResolution(manifest) || ref.at("revision") != manifest.revision.hex())
    throw Error("stale_resolution", "resolution identity or revision changed");
  auto entry = id(manifest.payload, "entry");
  if (auto *data = ref.find("manifest"); data && *data != manifest.payload)
    throw Error("stale_resolution", "manifest contents differ");
  auto target = Target::forTriple(text(manifest.payload.at("target"), "triple"),
                                  catalog.options.target.optimization);
  auto &engine = catalog.onTarget(target);
  auto selected = library::checkResolutions(engine, catalog.options.policy, entry);
  auto sig = readSignature(engine.view(), entry);
  const auto &inputs = manifest.payload.at("request");
  auto scope = wrapperScope(sig, inputs, !manifest.payload.at("contract").isNull());
  std::optional<library::Analysis> bounds;
  if (manifest.payload.find("bounds") && (sig.effects.memory || sig.effects.output))
    bounds = library::analyze(engine, entry, inputs);
  Object result{{"status", "compatible"}, {"entry", entry.str()},
                {"changes", Array{}},     {"resolution", ref},
                {"replayed", true},       {"selections", std::move(selected)}};
  result.merge(wrapperDetails(engine.view(), manifest, sig, scope, catalog.options.policy,
                              target, bounds ? &bounds->resources : nullptr));
  if (inputs.find("recovery"))
    for (auto &item : result.at("selections").array())
      if (item.at("id") == manifest.id.str())
        result["semantic_obligations"] = item.at("semantic_obligations");
  return result;
}

// Plan the wrapper on a disposable transaction. The caller must still pass
// all normal authorization, staging, publication and runtime checks.
Object materialize(Catalog &catalog, const Value &request, const Target &target,
                   const Path &path) {
  auto &engine = catalog.onTarget(target);
  auto &view = engine.view();
  auto scratch = catalog.draft->fork();
  bool flow = request.find("steps");
  bool formal =
      flow ? library::flowRequiresProof(request, path.calls) : proofRequested(request);
  std::vector<NodeID> subjects;
  formal |= std::ranges::any_of(path.calls, &Match::requiresFreshArena);
  std::set<NodeID> premises, expanded;
  Array steps, changes, stages;
  std::set<std::string> effects;
  for (size_t i = 0; i < path.calls.size(); i++) {
    auto &m = path.calls[i];
    auto &e = *m.entry;
    subjects.push_back(e.subject);
    bool needed = formal || m.checks.contains("contract") ||
                  (!flow && i + 1 < path.calls.size() &&
                   path.calls[i + 1].entry->specification->payload.at("requires") != true);
    if (needed) {
      auto claim = e.contract(view);
      if (!claim)
        return blocked("missing_callee_contract", e.subject.str());
      premises.insert(*claim);
      if (m.requiresFreshArena())
        expanded.insert(*claim);
    }
    steps.emplace_back(library::selectionStep(
        engine, m, flow ? library::stepRequirements(request, i, e) : request, needed));
    stages.emplace_back(m.value());
    for (const auto &effect : m.effects)
      effects.insert(effect.string());
  }
  auto normalized = request.object();
  normalized.erase("test");
  normalized.erase("entry");
  normalized["target"] = target.triple;
  auto policy = library::policyKey(catalog.options.policy).hex();
  bool bounded = library::needsBounds(request) || !expanded.empty();
  bool selected = request.find("result_step");
  auto *recovery = request.find("recovery");
  if (recovery) {
    try {
      normalized["recovery"] = library::recoveryPolicy(path.calls, *recovery);
    } catch (const Error &error) {
      return blocked("semantic_obligations", diagnostic(error));
    }
  }
  bool hierarchical = library::usesSubplans(request);
  auto digest = hash(hierarchical ? "library/hierarchy/1"
                     : recovery   ? "library/checked-flow/1"
                     : selected   ? "library/selected-result/1"
                     : bounded    ? "library/bounded/1"
                     : flow       ? "library/dataflow/1"
                                  : "library/pipeline/1",
                     encode(Array{normalized, steps, target.identity(), policy}))
                    .hex();
  auto entry =
      request.find("entry") ? id(request, "entry") : NodeID::named("library/entry/" + digest);
  auto put = [&](const Node &node) {
    if (auto *existing = scratch.find(node.id)) {
      if (existing->revision != node.revision)
        throw Error("conflict", "resolution cannot overwrite an existing binding",
                    node.id.str());
      return;
    }
    scratch.putExact(node);
    changes.emplace_back(creation(node));
  };
  auto fn = library::program(view, entry, subjects, request);
  put(fn);
  std::optional<NodeID> theorem, fixture;
  auto sig = Signature::fromPayload(fn.payload);
  auto scope = wrapperScope(sig, request, formal);
  if (formal) {
    if (scope == "unknown")
      return blocked("unmodeled_property", request.at("properties"));
    auto claim = library::programContract(entry, sig, request, premises, expanded);
    theorem = claim.id;
    put(claim);
  }
  if (auto *test = request.find("test")) {
    if (target != catalog.options.target || !target.isNative())
      return blocked("target_test_unavailable");
    auto payload = test->object();
    if (!payload.emplace("subject", entry.str()).second)
      throw Error("field", "test subject is derived");
    fixture = NodeID::named("library/test/" + entry.str() + "/" +
                            hash("test/1", encode(payload)).hex());
    put(testNode(*fixture, std::move(payload)));
  }
  Engine checked(catalog.store, scratch.preview(), catalog.options.cache);
  (void)packages::installed(checked.view());
  registerVerification(checked, target, catalog.options.runner, catalog.options.solver);
  checked.run("type_check", entry);
  Object analysisReport;
  if (recovery) {
    Array outstanding;
    try {
      analysisReport = library::checkRecovery(checked, entry, normalized, outstanding);
    } catch (const Error &error) {
      auto report = diagnostic(error).object();
      report["outstanding"] = std::move(outstanding);
      return blocked("semantic_obligations", std::move(report));
    }
  } else if (auto failure =
                 library::nativeOwnership(checked.view(), entry, request, path.calls))
    return blocked("native_ownership", std::move(*failure));
  library::checkResolutions(checked, catalog.options.policy, entry);
  auto analysis = library::analyze(checked, entry, request);
  auto failure = analysis.checkPlan(request);
  if (!failure.empty()) {
    auto result = blocked(failure.at("code").string(), failure.at("detail"),
                          failure.at("status").string());
    result["resources"] = analysis.resources;
    result["resource_evidence"] = analysis.pin;
    return result;
  }
  // A generated fixture must also pass before proposing native changes.
  // Never reuse a host observation as cross-target validation.
  std::set<NodeID> checkedInstances;
  for (const auto &call : path.calls) {
    auto &entry = *call.entry;
    if (!target.isNative() || !entry.instance ||
        !checkedInstances.insert(entry.subject).second || call.checks.contains("unit"))
      continue;
    for (auto &ref : entry.evidence->payload.at("obligations").array()) {
      auto id = NodeID::parse(ref.string());
      if (method(view.at(id)) != "unit")
        continue;
      auto sample = checkObligation(checked, id);
      if (sample.status != Status::Passed)
        return blocked("instance_fixture_failed", sample.value());
    }
  }
  Array evidence;
  Value proof;
  for (auto item : {theorem, fixture}) {
    if (!item)
      continue;
    auto verified = checkObligation(checked, *item);
    if (verified.status != Status::Proven && verified.status != Status::Passed)
      return blocked("unestablished_composition", verified.value(),
                     verified.status == Status::Disproven || verified.status == Status::Failed
                         ? "incompatible"
                         : "unknown");
    if (item == theorem)
      proof = library::evidencePin(checked.view(), verified);
    evidence.emplace_back(verified.value());
  }
  auto manifestID = NodeID::named("library/resolution/" + entry.str());
  Object payload{{"format", hierarchical ? library::Hierarchy
                            : recovery   ? library::CheckedFlow
                            : selected   ? library::SelectedResult
                            : bounded    ? library::Bounded
                            : flow       ? library::Dataflow
                                         : library::Resolution},
                 {"entry", entry.str()},
                 {"target", target.identity()},
                 {"policy", policy},
                 {"body", fn.revision.hex()},
                 {"request", normalized},
                 {"contract", proof},
                 {"steps", steps}};
  if (bounded)
    payload["bounds"] = analysis.pin;
  if (flow && bounded && analysis.sites.size() == stages.size())
    for (size_t i = 0; i < stages.size(); ++i)
      if (library::needsBounds(request.at("steps").array()[i]))
        std::get<Object>(stages[i].data)["call_resources"] =
            analysis.sites[i].at("resources");
  auto manifest = library::record(manifestID, payload);
  put(manifest);
  auto candidate = scratch.preview();
  (void)packages::installed(candidate);
  library::validate(candidate);
  auto details = wrapperDetails(candidate, manifest, sig, scope, catalog.options.policy,
                                target, bounded ? &analysis.resources : nullptr);
  Object result{{"status", "compatible"},
                {"entry", entry.str()},
                {"signature", sig.description()},
                {"resources", std::move(analysis.resources)},
                {"resource_evidence", std::move(analysis.pin)},
                {"effects", Array(effects.begin(), effects.end())},
                {"resolution", Object{{"id", manifestID.str()},
                                      {"revision", manifest.revision.hex()},
                                      {"manifest", manifest.payload}}},
                {"strategy", flow                  ? "dataflow"
                             : subjects.size() > 1 ? "compose"
                             : path.bindings.empty() && !path.calls.front().entry->instance
                                 ? "direct"
                                 : "instantiate"},
                {"bindings", path.bindings},
                {"steps", std::move(stages)},
                {"connections", path.links},
                {"changes", std::move(changes)},
                {"evidence", std::move(evidence)},
                {"plan_stats", statistics(checked)}};
  result.merge(std::move(details));
  if (recovery)
    result["semantic_obligations"] = std::move(analysisReport);
  return result;
}

Value Catalog::compose(std::string_view op, const Value &request) {
  if (request.find("resolution"))
    return replay(*this, request);
  if (!draft)
    throw Error("view", "a candidate transaction requires a branch or draft");
  if (!request.find("id") && !request.find("capability") && !request.find("generic") &&
      !request.find("output"))
    throw Error("field", "choose a requested output, capability or implementation");
  auto target = targetFor(options.target, request);
  if (!target)
    return blocked("unsupported_target", request.at("target"), "incompatible");
  if (request.find("steps"))
    return planDataflow(*this, request, *target);
  size_t depth = request.find("depth") ? request.at("depth").unsignedInteger() : 6;
  if (depth == 0 || depth > 8)
    throw Error("range", "composition depth must be 1..8");
  Array via;
  if (auto *intermediate = request.find("via"))
    via = intermediate->array();
  if (!via.empty() && via.size() >= depth)
    throw Error("range", "waypoints exceed composition depth");
  Array exclusions;
  std::optional<Object> rejected;
  size_t attempted = 0;
  auto attempt = [&](const Path &path) -> std::optional<Object> {
    if (attempted == MaxPlans)
      return blocked("search_limit", Object{{"attempted", attempted},
                                            {"first_failure", rejected->at("obligations")}});
    ++attempted;
    Object proposal;
    try {
      auto inputs = request.object();
      if (path.additional)
        inputs["requires"] = *path.additional;
      proposal = materialize(*this, inputs, *target, path);
    } catch (const Error &error) {
      // Another statically eligible connection can use a different transfer,
      // provider interface or generic instance. Keep searching in that case.
      if (error.code != "composition" && error.code != "type" && error.code != "ownership" &&
          error.code != "unsupported" && error.code != "arity" && error.code != "test" &&
          error.code != "unchecked_result")
        throw;
      proposal = blocked("unverified_candidate", diagnostic(error));
    }
    if (proposal.at("status") == "compatible") {
      if (path.additional) {
        proposal["status"] = "conditional";
        std::get<Array>(proposal.at("obligations").data)
            .emplace_back(
                Object{{"code", "additional_precondition"}, {"requires", *path.additional}});
      }
      return proposal;
    }
    if (!rejected)
      rejected = std::move(proposal);
    return {};
  };
  if (via.empty()) {
    for (auto &m : find(request)) {
      if (!m.accepted()) {
        if (exclusions.size() < 6)
          exclusions.emplace_back(
              Object{{"id", m.entry->implementation->id.str()}, {"reasons", m.reasons}});
        continue;
      }
      if (auto solution = attempt(Path{{m}, m.substitutions, {}}))
        return *solution;
    }
  }
  if (op == "specialize" || depth == 1 || !request.find("params") ||
      !request.find("output") || request.find("capability") || request.find("generic") ||
      request.find("id")) {
    if (!via.empty())
      throw Error("field", "waypoints require an unnamed input and output composition");
    if (rejected)
      return *rejected;
    return blocked("unsatisfied_selection", std::move(exclusions));
  }
  if (via.empty()) {
    if (auto steps = inferDataflow(request)) {
      auto inputs = request.object();
      inputs["steps"] = std::move(*steps);
      try {
        auto proposal = planDataflow(*this, normalize(inputs, "compose"), *target);
        if (proposal.at("status") == "compatible")
          return proposal;
        if (!rejected)
          rejected = proposal.object();
      } catch (const Error &error) {
        if (error.code != "composition" && error.code != "type" && error.code != "signature")
          throw;
      }
    }
  }
  // Breadth first, no recursion and no repeated implementation in a path.
  // Never deduplicate paths just by their output type: guarantees can differ.
  Object common = library::stageRequirements(request);
  std::vector<Path> paths(1);
  if (auto *required = request.find("required_effects"))
    for (auto &site : required->array())
      paths.front().missing.insert(site.string());
  // An operation that no unary continuation can perform must occur in
  // the first stage. Infer sites from typed bodies, not capability labels.
  std::set<std::string> later;
  if (!paths.front().missing.empty())
    for (auto &e : index->entries)
      if (e.direct && e.sig.parameters.size() == 1) {
        auto profile = decode(e.profile(engine).bytes);
        for (auto &site : profile.at("sites").array())
          later.insert(site.string());
      }
  size_t edges = 0, expanded = 0;
  std::map<std::pair<bool, NodeID>, Match> stages;
  std::map<std::pair<NodeID, NodeID>, Object> connections;
  std::optional<Path> conditional;
  bool truncated = false;
  for (size_t length = 1; length <= depth && !paths.empty(); ++length) {
    std::vector<Path> next, complete;
    for (const auto &prior : paths) {
      if (++expanded > MaxPaths) {
        truncated = true;
        break;
      }
      std::vector<size_t> candidates;
      if (!prior.calls.empty())
        candidates = index->continuations(prior.calls.back().entry->sig.result);
      for (auto offset : prior.calls.empty() ? index->visible : candidates) {
        const auto &e = index->entries[offset];
        Object bindings = prior.bindings;
        auto spec = common;
        if (prior.calls.empty()) {
          if (!unify(request.at("params"), e.sig.value().at("params"), bindings))
            continue;
          if (auto *pre = request.find("requires"))
            spec["requires"] = *pre;
        } else {
          if (std::ranges::any_of(prior.calls, [&](auto &m) { return m.entry == &e; }))
            continue;
          spec["requires"] = e.specification->payload.at("requires");
        }
        if (++edges > MaxEdges) {
          truncated = true;
          break;
        }
        auto output = e.sig.result.value();
        if (!via.empty() && length <= via.size() && !unify(via[length - 1], output, bindings))
          continue;
        auto finalBindings = bindings;
        bool done = length > 1 && length > via.size() &&
                    unify(request.at("output"), output, finalBindings);
        bool terminal = length == depth || (!via.empty() && length > via.size());
        if (!done && terminal)
          continue;
        auto stage = std::pair{prior.calls.empty(), e.implementation->id};
        auto it = stages.find(stage);
        if (it == stages.end())
          it = stages.emplace(stage, evaluate(e, spec)).first;
        auto candidate = prior;
        auto m = it->second;
        // A structural request with no explicit domain can be answered by
        // a conditional plan. Never narrow a caller-supplied domain, relax
        // a mandatory law, assume an internal link or invent a grant.
        if (prior.calls.empty() && !request.find("requires") && !proofRequested(request) &&
            m.status == "conditional" && m.reasons.size() == 1 &&
            m.reasons.front().at("code") == "additional_precondition" &&
            e.specification->payload.at("ensures").isNull()) {
          candidate.additional = e.specification->payload.at("requires");
          spec["requires"] = *candidate.additional;
          m = evaluate(e, spec);
        }
        if (!m.accepted()) {
          if (exclusions.size() < 12)
            exclusions.emplace_back(
                Object{{"id", e.implementation->id.str()}, {"reasons", m.reasons}});
          continue;
        }
        for (auto &site : m.sites)
          candidate.missing.erase(site.string());
        if (!candidate.missing.empty()) {
          if (terminal || !std::ranges::includes(later, candidate.missing))
            continue;
          done = false;
        }
        if (!prior.calls.empty()) {
          const auto &last = *prior.calls.back().entry;
          auto pair = std::pair{last.implementation->id, e.implementation->id};
          auto found = connections.find(pair);
          if (found == connections.end())
            found = connections.emplace(pair, library::connection(onTarget(*target), last, e))
                        .first;
          const auto &connection = found->second;
          if (connection.at("status") != "compatible") {
            if (exclusions.size() < 12)
              exclusions.emplace_back(connection);
            continue;
          }
          candidate.links.emplace_back(connection);
        }
        candidate.score += m.score;
        candidate.calls.emplace_back(std::move(m));
        candidate.bindings = std::move(bindings);
        if (done && complete.size() < MaxPaths) {
          complete.push_back(candidate);
          complete.back().bindings = std::move(finalBindings);
        } else if (done)
          truncated = true;
        if (!terminal) {
          if (next.size() < MaxPaths)
            next.emplace_back(std::move(candidate));
          else
            truncated = true;
        }
      }
      if (edges > MaxEdges)
        break;
    }
    std::stable_sort(complete.begin(), complete.end(),
                     [](auto &a, auto &b) { return a.score > b.score; });
    for (auto &candidate : complete) {
      if (candidate.additional) {
        if (!conditional)
          conditional = std::move(candidate);
        continue;
      }
      if (auto solution = attempt(candidate)) {
        solution->emplace("search", Object{{"expanded", expanded},
                                           {"edges", edges},
                                           {"attempted", attempted},
                                           {"truncated", truncated}});
        return *solution;
      }
    }
    if (expanded >= MaxPaths || edges > MaxEdges) {
      truncated |= !next.empty();
      break;
    }
    std::stable_sort(next.begin(), next.end(), [](auto &a, auto &b) {
      if (a.missing.size() != b.missing.size())
        return a.missing.size() < b.missing.size();
      return a.score > b.score;
    });
    paths = std::move(next);
  }
  if (conditional)
    if (auto solution = attempt(*conditional)) {
      solution->emplace("search", Object{{"expanded", expanded},
                                         {"edges", edges},
                                         {"attempted", attempted},
                                         {"truncated", truncated}});
      return *solution;
    }
  if (rejected)
    return *rejected;
  return blocked(truncated ? "search_limit" : "no_verified_composition",
                 Object{{"depth", depth},
                        {"expanded", expanded},
                        {"edges", edges},
                        {"excluded", std::move(exclusions)}});
}
} // namespace graphc::api::stdlib
