#include "Dataflow.h"
#include <algorithm>

namespace graphc::library {
Object stageRequirements(const Value &request) {
  Object common = request.object();
  for (auto key :
       {"params", "output", "requires", "ensures", "properties", "text", "via", "test",
        "entry", "depth", "required_effects", "steps", "generic", "bindings"})
    common.erase(key);
  // Filter out calls lacking a summary before expending a wrapper proof.
  if (proofRequested(request)) {
    auto evidence = request.find("evidence") ? request.at("evidence").array() : Array{};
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

Node programContract(NodeID entry, const Signature &sig, const Value &request,
                     const std::set<NodeID> &premises) {
  auto post = postcondition(sig, request);
  if (!post)
    throw Error("library", "unmodeled resolution postcondition", entry.str());
  return makeContract(NodeID::named("library/contract/" + entry.str()), entry,
                      request.find("requires") ? request.at("requires") : Value(true), *post,
                      {premises.begin(), premises.end()});
}

// A resolution can arrive through snapshot import or ordinary graph editing.
// A matching fingerprint alone only identifies code. Recheck the actual
// selection against the requested requirements and regenerate all the pins.
// The inventory and unselected alternatives never participate in replay.
void validateSelection(Engine &engine, const Node &manifest) {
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
  bool flow = is(manifest, Dataflow);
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
    require(!match.requiresFreshArena(), "entry-only evidence used as a summary");
    bool needsContract =
        formal || match.checks.contains("contract") ||
        (!flow && i + 1 < n && entries[i + 1].specification->payload.at("requires") != true);
    if (needsContract) {
      auto claim = e.contract(view);
      require(claim.has_value(), "selected call lacks required summary");
      premises.insert(*claim);
    }
    require(selectionStep(engine, match, flow ? Value(requirements) : request,
                          needsContract) == steps[i],
            "pinned call or evidence differs from the checked selection");
  }
  require(missing.empty(), "missing required operation site");
  const auto &pin = data.at("contract");
  require(pin.isNull() == !formal, "wrong wrapper evidence requirement");
  if (formal) {
    auto entry = NodeID::parse(data.at("entry").string());
    auto expected = programContract(entry, readSignature(view, entry), request, premises);
    auto *node = view.find(expected.id);
    require(node && node->revision == expected.revision,
            "wrapper contract differs from the selected requirements");
    auto evidence = checkObligation(engine, expected.id);
    require(evidence.status == Status::Proven && pin == evidencePin(view, evidence),
            "wrapper proof does not match the resolution");
  }
}
} // namespace graphc::library
