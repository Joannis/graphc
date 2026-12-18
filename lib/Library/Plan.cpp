#include "Dataflow.h"
#include "graphc/Packages/Native.h"
#include "graphc/Packages/Package.h"
#include <algorithm>

namespace graphc::library {
Node program(const Snapshot &snapshot, NodeID entry, std::span<const NodeID> subjects,
             const Value &request) {
  auto node = request.find("steps") ? dataflow(snapshot, entry, subjects, request)
                                    : pipeline(snapshot, entry, subjects);
  auto *sizes = request.find("sizes");
  if (!sizes)
    return node;
  auto sig = Signature::fromPayload(node.payload);
  return makeFunction(entry, sig,
                      Array{"assert", sizeGuard(sig, *sizes), node.payload.at("body")});
}

// A standalone estimate charges an argument import, misses other live
// owners and cannot see the sizes passed by preceding calls. Evaluate
// both whole-plan and individual call limits on the finished wrapper.
void deferBounds(Object &requirements) {
  if (auto it = requirements.find("constraints"); it != requirements.end())
    std::erase_if(std::get<Object>(it->second.data),
                  [](const auto &item) { return aggregateMetric(item.first); });
  if (auto it = requirements.find("evidence"); it != requirements.end())
    std::erase_if(std::get<Array>(it->second.data),
                  [](const auto &method) { return boundEvidence(method.string()); });
}

Object stageRequirements(const Value &request) {
  Object common = request.object();
  for (auto key : {"params", "output", "requires", "ensures", "properties", "text", "via",
                   "test", "entry", "depth", "required_effects", "steps", "result_step",
                   "generic", "bindings", "sizes", "recovery"})
    common.erase(key);
  deferBounds(common);
  // Filter out calls lacking a summary before expending a wrapper proof.
  if (proofRequested(request)) {
    auto evidence = common.contains("evidence") ? common.at("evidence").array() : Array{};
    if (std::ranges::find(evidence, Value("formal_proof")) == evidence.end())
      evidence.emplace_back("formal_proof");
    common["evidence"] = std::move(evidence);
  }
  return common;
}

Value evidencePin(const Snapshot &snapshot, const graphc::Evidence &evidence) {
  return Object{{"obligation", evidence.obligation.str()},
                {"revision", snapshot.at(evidence.obligation).revision.hex()},
                {"key", evidence.key.hex()},
                {"artifact", evidence.output.hex()}};
}

Value selectionStep(Engine &engine, const Match &m, const Value &request, bool contract) {
  auto &e = *m.entry;
  Array pins;
  for (const auto &ref : e.evidence->payload.at("obligations").array()) {
    const auto &node = engine.view().at(NodeID::parse(ref.string()));
    if (node.kind == NodeKind::Contract) {
      if ((!contract && !e.instance) || node.id != e.contract(engine.view()))
        continue;
    } else {
      auto *methods = request.find("evidence");
      if (!methods ||
          std::ranges::find(methods->array(), Value(method(node))) == methods->array().end())
        continue;
    }
    auto evidence = checkObligation(engine, node.id);
    if (evidence.status != Status::Passed && evidence.status != Status::Proven)
      throw Error("verification", "unsatisfied resolution evidence", node.id.str());
    pins.emplace_back(evidencePin(engine.view(), evidence));
  }
  return Object{
      {"subject", e.subject.str()},
      {"implementation", e.implementation->id.str()},
      {"fingerprint", engine.run("library_binding", e.implementation->id).output.hex()},
      {"objects", m.checks.contains("target_validation")
                      ? m.checks.at("target_validation").at("objects")
                      : Value(Array{})},
      {"evidence", std::move(pins)}};
}

Object connection(Engine &engine, const Entry &from, const Entry &to) {
  Object result{{"from", from.implementation->id.str()},
                {"to", to.implementation->id.str()},
                {"transfer", from.sig.result == to.sig.parameters[0]
                                 ? (from.sig.result.owner() ? "move" : "copy")
                                 : "borrow"}};
  const auto &pre = to.specification->payload.at("requires");
  if (pre == true) {
    result["status"] = "compatible";
    result["reason"] = "unconditional_input";
  } else {
    auto claim =
        evaluateClaim(engine, from,
                      Object{{"requires", from.specification->payload.at("requires")},
                             {"ensures", substituteResult(pre, Array{"result"})}});
    result.merge(claim);
  }
  return result;
}

bool requiresLifetimeCheck(const Entry &e, const Value &request) {
  if (e.sig.capabilities.empty())
    return false;
  const auto &external = e.applicability->payload.at("external");
  if (!packages::isNativeABI(external.at("abi")))
    return false;
  return std::ranges::any_of(e.sig.capabilities, [&](const auto &op) {
    const auto &use = external.at("operations").at(op.first).at("ownership");
    // Legacy direct schedules only expose the last call. Returning an
    // earlier value needs a full escape check, even for default ownership.
    return use != "value" && (use.find("protocol") || request.find("result_step"));
  });
}

// Inspect the concrete wrapper, including the implementation behind every
// selected helper. An unpinned native site cannot supply resource evidence.
// The operator still has to check the real grant set and resource ceiling.
std::optional<Object> nativeOwnership(const Snapshot &view, NodeID entry,
                                      const Value &request, std::span<const Match> calls) {
  if (!request.find("result_step") &&
      (!request.find("external") || request.at("external") != "native"))
    return {};
  // A plan has no application entry policy. Do not lose an operation pin
  // when the same selection also needs a resource protocol check.
  for (size_t i = 0; i < calls.size(); ++i) {
    const auto &e = *calls[i].entry;
    const auto &external = e.applicability->payload.at("external");
    if (e.sig.capabilities.empty() || !packages::isNativeABI(external.at("abi")))
      continue;
    for (const auto &[name, sig] : e.sig.capabilities)
      if (external.at("operations").at(name).find("obligations"))
        return Object{
            {"step", i}, {"operation", name}, {"reason", "requires_application_obligations"}};
  }
  if (std::ranges::any_of(
          calls, [&](const Match &m) { return requiresLifetimeCheck(*m.entry, request); })) {
    auto installation = packages::installed(view);
    try {
      if (installation && packages::checkApplicationResources(view, *installation, entry,
                                                              false, nullptr, true))
        return {};
      return Object{{"reason", "requires_resource_protocol_check"}};
    } catch (const Error &error) {
      if (!error.code.starts_with("resource_") && error.code != "unreleased_resource")
        throw;
      return Object{{"reason", error.code}, {"message", error.what()}, {"node", error.node}};
    }
  }
  // Keep the original direct-wrapper rules for contracts without protocols.
  const auto *steps = request.find("steps");
  struct Owner {
    const Entry *creator;
    std::string kind;
  };
  std::map<size_t, Owner> live;
  for (size_t i = 0; i < calls.size(); ++i) {
    const auto &e = *calls[i].entry;
    if (e.sig.capabilities.empty())
      continue;
    const auto &external = e.applicability->payload.at("external");
    if (!packages::isNativeABI(external.at("abi")))
      continue;
    const Value *step = steps ? &steps->array().at(i) : nullptr;
    for (const auto &[name, sig] : e.sig.capabilities) {
      const auto &operation = external.at("operations").at(name);
      const auto &use = operation.at("ownership");
      if (use == "value")
        continue;
      auto issue = [&](std::string reason) {
        return Object{{"step", i}, {"operation", name}, {"reason", std::move(reason)}};
      };
      Array wrapper{"external", name};
      for (size_t j = 0; j < sig.parameters.size(); ++j)
        wrapper.emplace_back(Array{"arg", j});
      if (e.sig.capabilities.size() != 1 || view.at(e.subject).payload.at("body") != wrapper)
        return issue("unmodeled_resource_protocol");
      const auto &kind = use.at("resource").string();
      if (use.at("mode") == "create") {
        if (step && step->find("when"))
          return issue("conditional_creator");
        if (i + 1 == calls.size())
          return issue("handle_expires_at_return");
        live.emplace(i, Owner{&e, kind});
        continue;
      }
      if (!i)
        return issue("missing_creator");
      size_t source = i - 1;
      if (step) {
        auto &args = step->at("args").array();
        if (args.empty() || args.front().array().front() != "step")
          return issue("expected_created_handle");
        source = args.front().array().at(1).unsignedInteger();
      }
      auto found = live.find(source);
      if (found == live.end())
        return issue("handle_not_live");
      // Separate applicability records can restrict individual operations
      // while sharing the same native contract. The linker additionally
      // enforces a single provider, including for projected snapshots.
      const auto &creator = *found->second.creator;
      if (creator.package != e.package || found->second.kind != kind ||
          creator.applicability->payload.at("external") != external)
        return issue("different_resource_domain");
      // Even a conditional release ends the known lifetime on this path.
      if (use.at("mode") == "release")
        live.erase(found);
    }
  }
  return {};
}

Node programContract(NodeID entry, const Signature &sig, const Value &request,
                     const std::set<NodeID> &premises, const std::set<NodeID> &expanded) {
  auto post = postcondition(sig, request);
  if (!post)
    throw Error("library", "unmodeled resolution postcondition", entry.str());
  Value pre = request.find("requires") ? request.at("requires") : Value(true);
  if (auto *sizes = request.find("sizes")) {
    auto predicate = sizeGuard(sig, *sizes);
    pre = pre == true ? predicate : Value(Array{"and", pre, predicate});
  }
  if (!expanded.empty()) {
    auto conjunct = [](Value &value, Value condition) {
      value = value == true ? std::move(condition)
                            : Value(Array{"and", value, std::move(condition)});
    };
    if (auto *budget = request.find("memory_bytes"))
      conjunct(pre, Array{"ge", Array{"memory_limit"}, *budget});
    if (auto *limits = request.find("constraints"))
      for (auto &[key, bound] : limits->object()) {
        auto name = metric(key);
        if (name == "auxiliary_memory")
          conjunct(*post, Array{"le", Array{"memory_peak"}, bound});
        if (name == "output_bytes" && sig.effects.output)
          conjunct(*post, Array{"le", Array{"output_length"}, bound});
      }
  }
  auto law = makeContract(NodeID::named("library/contract/" + entry.str()), entry, pre, *post,
                          {premises.begin(), premises.end()});
  if (expanded.empty())
    return law;
  auto payload = law.payload.object();
  Array calls;
  for (auto claim : expanded)
    calls.emplace_back(claim.str());
  payload["arena_calls"] = std::move(calls);
  return contractNode(law.id, payload);
}

// A resolution can arrive through snapshot import or ordinary graph editing.
// A matching fingerprint alone only identifies code. Recheck the actual
// selection against the requested requirements and regenerate all the pins.
// The inventory and unselected alternatives never participate in replay.
Object validateSelection(Engine &engine, const Node &manifest) {
  Object report;
  const auto &data = manifest.payload;
  const auto &request = data.at("request");
  const auto &view = engine.view();
  auto require = [&](bool ok, std::string message) {
    if (!ok)
      throw Error("stale_resolution", std::move(message), manifest.id.str());
  };
  require(!request.find("entry") && !request.find("test") && !request.find("resolution") &&
              normalize(request, "compose") == request,
          "expected canonical resolution inputs");
  const auto &identity = data.at("target");
  auto target = Target::forTriple(identity.at("triple").string(),
                                  identity.at("optimization").unsignedInteger());
  require(request.at("target") == target.triple, "target does not match request");
  const auto &steps = data.at("steps").array();
  auto n = steps.size();
  bool flow = request.find("steps");
  bool single = n == 1 && !flow;
  bool named = request.find("id") || request.find("capability") || request.find("generic");
  require(single ? (named || request.find("output"))
                 : (!named && request.find("params") && request.find("output")),
          "missing or mismatched pipeline endpoints");
  auto depth = request.find("depth") ? request.at("depth").unsignedInteger() : flow ? 8 : 6;
  require(depth >= n && depth <= 8, "pipeline exceeds requested depth");
  auto *via = request.find("via");
  if (via && !via->array().empty())
    require(via->array().size() == n - 1, "wrong number of intermediate results");
  std::vector<Entry> entries;
  std::set<NodeID> seen, premises;
  std::set<std::string> missing;
  if (auto *sites = request.find("required_effects"))
    for (auto &site : sites->array())
      missing.insert(site.string());
  for (auto &step : steps) {
    auto impl = NodeID::parse(step.at("implementation").string());
    require(flow || seen.insert(impl).second, "repeated implementation");
    entries.push_back(Entry::read(view, view.at(impl)));
  }

  Object bindings;
  bool formal =
      proofRequested(request) ||
      (flow && (request.find("requires") || std::ranges::any_of(entries, [](const auto &e) {
                  return e.specification->payload.at("requires") != true;
                })));
  std::vector<Match> matches;
  std::set<NodeID> expanded;
  Matcher matcher{engine, target, nullptr, MaxMemoryBytes, true};
  for (size_t i = 0; i < n; ++i) {
    const auto &e = entries[i];
    const auto &selector = flow ? request.at("steps").array().at(i) : request;
    if (auto *id = selector.find("id"))
      require(e.refersTo(NodeID::parse(id->string())),
              "implementation is outside the requested binding");
    if (auto *key = selector.find("capability"))
      require(*key == e.key() || *key == e.capability->id.str(),
              "different capability requested");
    Object requirements = single ? request.object() : stageRequirements(request);
    if (flow) {
      requirements = stepRequirements(request, i, e).object();
    } else if (!single) {
      if (i == 0) {
        require(unify(request.at("params"), e.sig.value().at("params"), bindings),
                "input binding changed");
        if (auto *pre = request.find("requires"))
          requirements["requires"] = *pre;
      } else {
        require(connection(engine, entries[i - 1], e).at("status") == "compatible",
                "stage precondition no longer established");
        requirements["requires"] = e.specification->payload.at("requires");
      }
      if (i + 1 == n)
        require(unify(request.at("output"), e.sig.result.value(), bindings),
                "output binding changed");
      else if (via && !via->array().empty())
        require(unify(via->array()[i], e.sig.result.value(), bindings),
                "intermediate binding changed");
    }
    auto match = matcher.evaluate(e, requirements);
    require(match.accepted(), "implementation does not satisfy selection requirements");
    for (auto &site : match.sites)
      missing.erase(site.string());
    formal |= match.requiresFreshArena();
    matches.emplace_back(std::move(match));
  }
  auto selectedEntry = NodeID::parse(data.at("entry").string());
  if (auto *policy = request.find("recovery")) {
    require(recoveryPolicy(matches, *policy) == *policy, "missing operation pins");
    Array outstanding;
    report = checkRecovery(engine, selectedEntry, request, outstanding);
  } else
    require(!nativeOwnership(view, selectedEntry, request, matches),
            "unestablished native resource lifetime");
  for (size_t i = 0; i < n; ++i) {
    auto &match = matches[i];
    auto &e = entries[i];
    bool needsContract =
        formal || match.checks.contains("contract") ||
        (!flow && i + 1 < n && entries[i + 1].specification->payload.at("requires") != true);
    if (needsContract) {
      auto claim = e.contract(view);
      require(claim.has_value(), "selected call lacks required summary");
      premises.insert(*claim);
      if (match.requiresFreshArena())
        expanded.insert(*claim);
    }
    require(selectionStep(engine, match, flow ? stepRequirements(request, i, e) : request,
                          needsContract) == steps[i],
            "pinned call or evidence differs from the checked selection");
  }
  require(missing.empty(), "missing required operation site");
  require(bool(data.find("bounds")) == (needsBounds(request) || !expanded.empty()),
          "missing or unexpected resource evidence");
  if (data.find("bounds")) {
    auto analysis = analyze(engine, NodeID::parse(data.at("entry").string()), request);
    require(analysis.pin == data.at("bounds"), "resource analysis has changed");
    require(analysis.checkPlan(request).empty(), "unsatisfied program resource requirement");
  }
  const auto &pin = data.at("contract");
  require(pin.isNull() == !formal, "wrong wrapper evidence requirement");
  if (formal) {
    auto entry = NodeID::parse(data.at("entry").string());
    auto expected =
        programContract(entry, readSignature(view, entry), request, premises, expanded);
    auto *node = view.find(expected.id);
    require(node && node->revision == expected.revision,
            "wrapper contract differs from the selected requirements");
    auto evidence = checkObligation(engine, expected.id);
    require(evidence.status == Status::Proven && pin == evidencePin(view, evidence),
            "wrapper proof does not match the resolution");
  }
  return report;
}
} // namespace graphc::library
