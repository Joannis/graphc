#include "graphc/Verification/Verification.h"
#include <algorithm>
#include <array>

namespace graphc {
namespace {
constexpr std::array<std::string_view, 9> StatusNames{
    "not_evaluated", "passed",  "failed",      "proven", "disproven",
    "unknown",       "timeout", "unsupported", "stale"};

Status parseStatus(std::string_view s) {
  auto pos = std::find(StatusNames.begin(), StatusNames.end(), s);
  if (pos == StatusNames.end())
    throw Error("evidence", "unrecognized verification result");
  return static_cast<Status>(pos - StatusNames.begin());
}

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

std::string_view name(Status status) { return StatusNames.at(static_cast<size_t>(status)); }
std::string_view name(Policy p) {
  switch (p) {
  case Policy::Default:
    return "default";
  case Policy::Tested:
    return "tested";
  case Policy::Critical:
    return "critical";
  }
  throw Error("policy", "invalid verification policy");
}
Policy policy(std::string_view s) {
  for (auto p : {Policy::Default, Policy::Tested, Policy::Critical})
    if (s == name(p))
      return p;
  throw Error("policy", "unknown verification policy: " + std::string(s));
}

Value diagnostic(const Error &e) {
  return Object{{"error", e.code}, {"message", e.what()}, {"node", e.node}};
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
    if (name == "type_check" || name == "verify_contract" || name == "verify_proof")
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
                                   {"nodes", std::move(nodes)},
                                   {"nodes_truncated", s.executedNodes.size() > 100},
                                   {"unchanged", s.unchangedOutputs},
                                   {"changed", s.changedOutputs},
                                   {"failures", s.failures}});
    }
  }
  Object result{{"solver_checks", engine.events("solver_check")},
                {"jit_links", engine.events("jit_link")},
                {"compilation_executions", compilations},
                {"test_executions", tests},
                {"verification_executions", checks},
                {"query_executions", executed},
                {"query_reused", reused},
                {"cache_validations", validations},
                {"memory_hits", hits}};
  if (verbose)
    result["queries"] = std::move(queries);
  return result;
}

Value Report::value(const Engine &engine, bool verbose) const {
  Array observations;
  for (const auto &entry : evidence)
    if (verbose || !satisfied(entry))
      observations.push_back(entry.value());
  return Object{{"ok", ok()},
                {"policy", name(required)},
                {"checked", checked},
                {"obligations", evidence.size()},
                {"results", std::move(observations)},
                {"diagnostics", diagnostics},
                {"stats", statistics(engine, verbose)},
                {"snapshot", engine.view().digest().hex()}};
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

Report verify(Engine &engine, Policy required, unsigned jobs) {
  Report report{required, 0, {}, {}};
  std::set<NodeID> untested, unproven;
  std::vector<QueryRequest> functions, obligations;
  for (const auto &[id, node] : engine.view().nodes()) {
    if (node->kind == NodeKind::Function)
      functions.push_back({"type_check", id});
    else if (node->kind == NodeKind::Test || node->kind == NodeKind::Contract ||
             node->kind == NodeKind::Proof)
      obligations.push_back({obligationQuery(node->kind), id});
  }
  {
    auto checks = engine.runMany(functions, jobs);
    for (size_t i = 0; i < functions.size(); ++i) {
      try {
        checks[i].get();
        ++report.checked;
        untested.insert(functions[i].id);
        unproven.insert(functions[i].id);
      } catch (const Error &e) {
        report.diagnostics.push_back(diagnostic(e));
      }
    }
  }
  auto observations = engine.runMany(obligations, jobs);
  for (size_t i = 0; i < obligations.size(); ++i) {
    auto id = obligations[i].id;
    const auto &node = engine.view().at(id);
    try {
      report.evidence.push_back(evaluate(observations[i].get(), node));
      if (node.kind == NodeKind::Test)
        untested.erase(report.evidence.back().subject);
      else if (node.kind == NodeKind::Contract)
        unproven.erase(report.evidence.back().subject);
    } catch (const Error &e) {
      report.diagnostics.push_back(
          diagnostic(Error(e.code, e.what(), e.node.empty() ? id.str() : e.node)));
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
  return report;
}

void authorize(const Snapshot &base, const Snapshot &candidate, Access access) {
  if (access == Access::Specification)
    return;
  for (const auto &[id, old] : base.nodes()) {
    auto *node = candidate.find(id);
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
