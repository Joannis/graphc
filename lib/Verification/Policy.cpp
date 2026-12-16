#include "../Semantics/Functions.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Verification.h"
#include <algorithm>

namespace graphc {
namespace {
const char *obligationQuery(NodeKind kind) {
  return kind == NodeKind::Test       ? "run_test"
         : kind == NodeKind::Contract ? "verify_contract"
                                      : "verify_proof";
}

Evidence evaluate(const QueryResult &result, const Node &node) {
  auto observation = decode(result.bytes);
  auto status = parseStatus(observation.at("status").string());
  if (node.kind == NodeKind::Test &&
      (status == Status::Proven || status == Status::Disproven))
    throw Error("evidence", "a test cannot establish a formal result", node.id.str());
  if (node.kind != NodeKind::Test && status == Status::Passed)
    throw Error("evidence", "a formal obligation requires proof", node.id.str());
  auto key = hash("verification", result.identity.hex() + result.inputs.hex());
  return {node.id,
          NodeID::parse(observation.at("subject").string()),
          node.kind,
          status,
          key,
          result.output,
          result.reusable,
          observation.at("details")};
}
bool satisfied(const Evidence &e) {
  return e.kind == NodeKind::Test ? e.status == Status::Passed : e.status == Status::Proven;
}
void rejectChange(NodeID id, std::string reason) {
  throw Error("protected", std::move(reason) + " requires specification access", id.str());
}
} // namespace

std::string_view name(Policy p) {
  switch (p) {
  case Policy::Default:
    return "default";
  case Policy::Tested:
    return "tested";
  case Policy::Critical:
    return "critical";
  case Policy::Release:
    return "release";
  }
  throw Error("policy", "invalid verification policy");
}
Policy policy(std::string_view s) {
  for (auto p : {Policy::Default, Policy::Tested, Policy::Critical, Policy::Release})
    if (s == name(p))
      return p;
  throw Error("policy", "unknown verification policy: " + std::string(s));
}

Value Evidence::value() const {
  return Object{{"obligation", obligation.str()},
                {"subject", subject.str()},
                {"kind", name(kind)},
                {"status", name(status)},
                {"key", key.hex()},
                {"evidence", output.hex()},
                {"reusable", reusable},
                {"details", details}};
}

bool Report::ok() const {
  return diagnostics.empty() && std::all_of(evidence.begin(), evidence.end(), satisfied);
}

Value statistics(const Engine &engine, bool verbose) {
  uint64_t validations = 0, executed = 0, reused = 0, hits = 0, checks = 0, tests = 0,
           compilations = 0;
  Object queries;
  for (const auto &[name, s] : engine.statistics()) {
    validations += s.validations;
    executed += s.executions;
    reused += s.reused;
    hits += s.memoryHits;
    if (name == "run_test")
      tests += s.executions;
    if (name == "compile")
      compilations += s.executions;
    if (name == "type_check" || name == "check_module" || name == "verify_contract" ||
        name == "verify_proof" || name == "reproduce")
      checks += s.executions;
    if (verbose) {
      Array nodes;
      for (auto id : s.executedNodes) {
        if (nodes.size() == 100)
          break;
        nodes.emplace_back(id.str());
      }
      queries.emplace(name, Object{{"executed", s.executions},
                                   {"reused", s.reused},
                                   {"memory_hits", s.memoryHits},
                                   {"validations", s.validations},
                                   {"blob_reads", s.blobReads},
                                   {"fingerprint_hits", s.fingerprintHits},
                                   {"nodes", std::move(nodes)},
                                   {"nodes_truncated", s.executedNodes.size() > 100},
                                   {"unchanged", s.unchangedOutputs},
                                   {"changed", s.changedOutputs},
                                   {"failures", s.failures}});
    }
  }
  Object result{
      {"solver_checks", engine.events("solver_check")},
      {"jit_links", engine.events("jit_link")},
      {"compilation_executions", compilations + engine.events("reproduction_compile")},
      {"test_executions", tests},
      {"test_cases", engine.events("test_case")},
      {"verification_executions", checks},
      {"query_executions", executed},
      {"query_reused", reused},
      {"cache_validations", validations},
      {"memory_hits", hits}};
  if (verbose)
    result["queries"] = std::move(queries);
  if (verbose && engine.events("cache_reader"))
    result["parallel_cache_readers"] = engine.events("cache_reader");
  if (engine.events("reproduction_compile"))
    result["reproduction_compilations"] = engine.events("reproduction_compile");
  for (auto event : {"type_checks_carried", "objects_carried"})
    if (engine.events(event))
      result[event] = engine.events(event);
  return result;
}

Value Report::value(const Engine &engine, bool verbose) const {
  Array observations;
  for (const auto &entry : evidence)
    if (verbose || !satisfied(entry))
      observations.push_back(entry.value());
  if (verbose)
    observations.insert(observations.end(), artifacts.begin(), artifacts.end());
  Object result{{"ok", ok()},
                {"policy", name(required)},
                {"checked", checked},
                {"obligations", evidence.size() + artifacts.size()},
                {"results", std::move(observations)},
                {"diagnostics", diagnostics},
                {"stats", statistics(engine, verbose)},
                {"snapshot", engine.view().digest().hex()}};
  if (target) {
    result.erase("policy");
    result["target"] = target->str();
  } else if (required == Policy::Release)
    result["reproducible_artifacts"] = artifacts.size();
  return result;
}

std::optional<Evidence> cachedEvidence(Engine &engine, NodeID obligation) {
  if (engine.cacheMode() != CacheMode::LookupOnly)
    throw Error("cache_mode", "evidence inspection requires lookup-only mode");
  auto *node = engine.view().find(obligation);
  if (!node || (node->kind != NodeKind::Test && node->kind != NodeKind::Contract &&
                node->kind != NodeKind::Proof))
    return std::nullopt;
  try {
    return evaluate(engine.run(obligationQuery(node->kind), node->id), *node);
  } catch (const Error &error) {
    if (error.code == "cache_miss")
      return std::nullopt;
    throw;
  }
}

std::vector<NodeID> obligationsFor(const Snapshot &snapshot, NodeID target) {
  auto kind = snapshot.at(target).kind;
  if (kind == NodeKind::Contract || kind == NodeKind::Test || kind == NodeKind::Proof)
    return {target};
  if (kind != NodeKind::Function)
    throw Error("verification", "expected a function or obligation", target.str());
  std::set<NodeID> selected;
  for (auto edge : snapshot.incoming(target)) {
    auto other = snapshot.at(edge.target).kind;
    if (other != NodeKind::Test && other != NodeKind::Contract)
      continue;
    selected.insert(edge.target);
    if (other == NodeKind::Contract)
      for (auto dependent : snapshot.incoming(edge.target))
        if (snapshot.at(dependent.target).kind == NodeKind::Proof)
          selected.insert(dependent.target);
  }
  return {selected.begin(), selected.end()};
}

namespace {
Report resolve(Engine &engine, Policy required, unsigned jobs, std::optional<NodeID> target) {
  Report report{required, 0, {}, {}, {}, target};
  bool hasIntegration = false;
  std::set<NodeID> untested, unproven;
  std::vector<QueryRequest> functions, obligations;
  std::optional<detail::FunctionPlan> plan;
  const auto &snapshot = engine.view();
  if (target) {
    if (snapshot.at(*target).kind == NodeKind::Function)
      functions.push_back({"type_check", *target});
    for (auto id : obligationsFor(snapshot, *target))
      obligations.push_back({obligationQuery(snapshot.at(id).kind), id});
  } else {
    try {
      (void)publicExports(engine);
    } catch (const Error &e) {
      report.diagnostics.push_back(diagnostic(e));
    }
    plan.emplace(engine, "types");
    if (plan->previous && *plan->previous != "checked")
      throw Error("corrupt", "invalid type check summary");
    report.checked = plan->carried();
    engine.event("type_checks_carried", plan->carried());
    for (auto id : plan->work)
      functions.push_back({"type_check", id});
    if (required == Policy::Tested || required == Policy::Critical) {
      auto &missing = required == Policy::Tested ? untested : unproven;
      auto ids = snapshot.select({NodeKind::Function});
      missing.insert(ids.begin(), ids.end());
    }
    for (auto id : snapshot.select({NodeKind::Test, NodeKind::Contract, NodeKind::Proof}))
      obligations.push_back({obligationQuery(snapshot.at(id).kind), id});
  }
  {
    auto checks = engine.runMany(functions, jobs);
    bool reusable = true;
    for (size_t i = 0; i < functions.size(); ++i) {
      try {
        reusable &= checks[i].get().reusable;
        ++report.checked;
      } catch (const Error &e) {
        untested.erase(functions[i].id);
        unproven.erase(functions[i].id);
        report.diagnostics.push_back(diagnostic(e));
      }
    }
    if (plan && reusable && report.diagnostics.empty())
      plan->publish("checked");
  }
  auto observations = engine.runMany(obligations, jobs);
  for (size_t i = 0; i < obligations.size(); ++i) {
    auto id = obligations[i].id;
    const auto &node = engine.view().at(id);
    try {
      report.evidence.push_back(evaluate(observations[i].get(), node));
      if (node.kind == NodeKind::Test) {
        const auto *suite = node.payload.find("suite");
        if (suite && suite->string() == "integration")
          hasIntegration = true;
        else if (!suite || suite->string() == "unit")
          untested.erase(report.evidence.back().subject);
      } else if (node.kind == NodeKind::Contract)
        unproven.erase(report.evidence.back().subject);
    } catch (const Error &e) {
      report.diagnostics.push_back(diagnostic(e.atNode(id.str())));
    }
  }
  if (required == Policy::Tested)
    for (auto id : untested)
      report.diagnostics.push_back(
          diagnostic(Error("missing_test", "function requires a test", id.str())));
  if (required == Policy::Critical)
    for (auto id : unproven)
      report.diagnostics.push_back(diagnostic(
          Error("missing_contract", "function requires a verified contract", id.str())));
  if (required == Policy::Release) {
    if (!hasIntegration)
      report.diagnostics.push_back(
          diagnostic(Error("missing_integration", "release requires an integration test")));
    if (report.ok()) {
      functions.clear();
      for (auto id : snapshot.select({NodeKind::Function}))
        functions.push_back({"reproduce", id});
      auto checks = engine.runMany(functions, jobs);
      for (size_t i = 0; i < functions.size(); ++i) {
        try {
          const auto &result = checks[i].get();
          auto observation = decode(result.bytes);
          if (observation.at("status").string() != "passed")
            throw Error("nonreproducible", "artifact check failed", functions[i].id.str());
          auto object = Digest::parse(observation.at("object").string());
          auto key = hash("verification", result.identity.hex() + result.inputs.hex());
          report.artifacts.emplace_back(Object{{"kind", "reproducible_artifact"},
                                               {"subject", functions[i].id.str()},
                                               {"status", "passed"},
                                               {"object", object.hex()},
                                               {"key", key.hex()},
                                               {"evidence", result.output.hex()}});
        } catch (const Error &e) {
          report.diagnostics.push_back(diagnostic(e));
        }
      }
    }
  }
  return report;
}
} // namespace

Report verify(Engine &engine, Policy required, unsigned jobs) {
  return resolve(engine, required, jobs, {});
}

Report verifyTarget(Engine &engine, NodeID target, unsigned jobs) {
  return resolve(engine, Policy::Default, jobs, target);
}

void authorize(const Snapshot &base, const Snapshot &candidate, Access access) {
  if (access == Access::Specification)
    return;
  for (auto id : candidate.changesFrom(base)) {
    auto *old = base.find(id);
    auto *node = candidate.find(id);
    if (!old) {
      if (node && Module::accepts(*node))
        rejectChange(id, "export creation");
      continue;
    }
    if (node && node->revision == old->revision)
      continue;
    if (!node)
      rejectChange(id, "removal");
    if (old->kind != NodeKind::Function || node->kind != NodeKind::Function)
      rejectChange(id, "specification change");
    if (assertionChanges(old->payload.at("body"), node->payload.at("body")).removed)
      rejectChange(id, "assertion removal, change or relocation");
    for (auto facet : {DependencyKind::Interface, DependencyKind::Contract,
                       DependencyKind::Effect, DependencyKind::Layout, DependencyKind::ABI,
                       DependencyKind::Resource, DependencyKind::Environment})
      if (old->fingerprint(facet) != node->fingerprint(facet))
        rejectChange(id, "change to " + std::string(name(facet)));
  }
}
} // namespace graphc
