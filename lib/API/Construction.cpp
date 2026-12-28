#include "Construction.h"
#include "../Verification/Sampling.h"
#include "Library.h"
#include <algorithm>

namespace graphc::api::construction {
size_t bound(const Value &request, std::string_view field, size_t fallback, size_t maximum) {
  auto *option = request.find(field);
  auto value = option ? option->unsignedInteger() : fallback;
  if (!value || value > maximum)
    throw Error("range", std::string(field) + " must be 1.." + std::to_string(maximum));
  return value;
}

Search::Search(Store &store, Engine &engine, const SessionOptions &options, NodeID entry,
               const Value &request)
    : store(store), base(engine), options(options), entry(entry),
      candidates(bound(request, "candidates", 96, 512)),
      attempts(bound(request, "attempts", 12, 64)) {}

bool Search::learn(const Evidence &e, const Snapshot &view) {
  if (e.kind != NodeKind::Contract || e.subject != entry || e.status != Status::Disproven ||
      cases.size() >= 64)
    return false;
  auto *example = e.details.find("counterexample");
  if (!example || flag(*example, "abstract") || example->find("proof_index") ||
      !example->find("args"))
    return false;
  auto &contract = view.at(e.obligation);
  auto &inputs = example->at("args").array();
  for (auto &refutation : cases)
    if (refutation.contract == e.obligation && refutation.args == inputs)
      return false;
  if (encode(inputs).size() > 4096)
    return false;
  auto post = checkPostcondition(contract.payload.at("contract").at("ensures"),
                                 readSignature(view, entry, true));
  cases.push_back({e.obligation, contract.revision, inputs, std::move(post)});
  witnesses.emplace_back(Object{{"contract", e.obligation.str()},
                                {"args", inputs},
                                {"reason", example->at("reason")},
                                {"key", e.key.hex()},
                                {"evidence", e.output.hex()},
                                {"reusable", e.reusable},
                                {"canonical", flag(*example, "canonical")}});
  return true;
}

bool Search::reject(const Function &fn, const Snapshot &view) {
  if (fn.sig.effects != Effects{} || !fn.callees.empty() || fn.taskGroup ||
      fn.sig.hasCollections() || !fn.sig.capabilities.empty())
    return false;
  size_t budget = 8192;
  for (const auto &item : cases) {
    if (view.at(item.contract).revision != item.revision)
      throw Error("proposal", "search modified a refuted contract", item.contract.str());
    try {
      auto actual = detail::evaluateGround(fn.body, item.args, {}, {}, budget);
      if (!detail::evaluateGround(item.post, item.args, actual, {}, budget).boolean())
        return true;
    } catch (const Error &) {
      // Unmodeled evaluation, including guard failure, goes to the verifier.
      return false;
    }
  }
  return false;
}

namespace {
// An explicit generalization request may rebind the formal dependencies
// of existing caller contracts. Derive these edges here so callers cannot
// inject a changed predicate or silently remove earlier requirements.
Array linkCalls(const Snapshot &before, const Array &changes, NodeID summary) {
  Array links;
  for (auto &step : changes) {
    if (step.at("op") != "graph.mutate")
      continue;
    auto caller = id(step.at("args"));
    for (auto key : obligationsFor(before, caller)) {
      auto &contract = before.at(key);
      if (contract.kind != NodeKind::Contract || id(contract.payload, "subject") != caller ||
          contract.payload.find("projection"))
        continue;
      auto payload = contract.payload.object();
      auto formula = payload.at("contract").object();
      auto dependencies = formula.at("assumptions").array();
      dependencies.emplace_back(summary.str());
      formula["assumptions"] = std::move(dependencies);
      payload["contract"] = std::move(formula);
      links.emplace_back(Object{{"op", "graph.mutate"},
                                {"args", Object{{"id", key.str()},
                                                {"payload", std::move(payload)},
                                                {"if_revision", contract.revision.hex()}}}});
      if (changes.size() + links.size() > 256)
        throw Error("limit", "linked proposal exceeds a single batch");
    }
  }
  return links;
}
} // namespace

bool Search::propose(const Array &changes, std::optional<NodeID> callSummary) {
  base.invocation().check();
  if (exhausted() || !proposal.empty())
    return false;
  ++inspected;
  try {
    auto draft = store.scratch(base.view());
    stageProposal(draft, changes);
    auto initial = draft.preview();
    authorize(base.view(), initial, Access::Implementation);
    Array links;
    if (callSummary) {
      auto &contract = initial.at(*callSummary);
      if (contract.kind != NodeKind::Contract || id(contract.payload, "subject") != entry)
        throw Error("proposal", "expected a summary of the proposed entry");
      links = linkCalls(base.view(), changes, *callSummary);
      if (!links.empty())
        stageProposal(draft, links);
    }
    Engine candidate(store, draft.preview(), options.cache, base.invocation());
    struct Accumulate {
      Engine &into, &from;
      ~Accumulate() { into.includeStatistics(from); }
    } accumulate{base, candidate};
    auto &view = candidate.view();
    registerVerification(candidate, options.target, options.runner, options.solver);
    auto fn = Function::deserialize(candidate.run("type_check", entry).bytes);
    if (reject(fn, view)) {
      ++filtered;
      return false;
    }
    ++checked;
    // Give the search a counterexample before doing expensive whole-graph
    // work. Reuse this exact evidence in the policy check on a winning trial.
    size_t contracts = 0;
    for (auto obligation : obligationsFor(view, entry)) {
      auto &node = view.at(obligation);
      if (node.kind != NodeKind::Contract || id(node.payload, "subject") != entry)
        continue;
      auto evidence = checkObligation(candidate, obligation);
      if (evidence.status != Status::Proven) {
        learn(evidence, view);
        failure = Object{{"code", name(evidence.status)},
                         {"obligation", obligation.str()},
                         {"key", evidence.key.hex()}};
        return false;
      }
      ++contracts;
    }
    if (!contracts)
      throw Error("missing_contract", "a proven contract is required", entry.str());
    ++full;
    auto report = verify(candidate, options.policy, options.jobs);
    if (!report.ok()) {
      if (!report.diagnostics.empty())
        failure = report.diagnostics.front();
      else
        for (auto &e : report.evidence)
          if (e.status != Status::Proven && e.status != Status::Passed) {
            failure = Object{{"code", name(e.status)},
                             {"obligation", e.obligation.str()},
                             {"key", e.key.hex()}};
            break;
          }
      policyFailure = failure;
      return false;
    }
    for (auto &e : report.evidence)
      if (e.subject == entry)
        proofs.emplace_back(Object{{"obligation", e.obligation.str()},
                                   {"key", e.key.hex()},
                                   {"evidence", e.output.hex()},
                                   {"status", name(e.status)},
                                   {"reusable", e.reusable}});
    snapshot = view.digest().hex();
    proposal = changes;
    proposal.insert(proposal.end(), links.begin(), links.end());
    return true;
  } catch (const Error &e) {
    base.invocation().check();
    failure = diagnostic(e);
    return false;
  }
}

Object Search::response(std::string_view fallback) const {
  Object result{{"entry", entry.str()},
                {"snapshot", base.view().digest().hex()},
                {"status", proposal.empty() ? fallback : "verified"},
                {"changes", proposal},
                {"witnesses", witnesses},
                {"evidence", proofs},
                {"search", Object{{"inspected", inspected},
                                  {"refuted_by_witness", filtered},
                                  {"verification_attempts", checked},
                                  {"policy_checks", full},
                                  {"limit_reached", proposal.empty() && exhausted()}}}};
  if (proposal.empty()) {
    if (!policyFailure.isNull())
      result["policy_rejection"] = policyFailure;
    if (!failure.isNull())
      result["last_rejection"] = failure;
  } else
    result["candidate"] = snapshot;
  return result;
}
} // namespace graphc::api::construction
