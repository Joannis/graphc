#include "../Semantics/Functions.h"
#include "Analysis.h"
#include "Application.h"
#include "Assertions.h"
#include "Engineering.h"
#include "graphc/Lowering/Compiler.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/WebAssembly.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Library.h"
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

void ObjectReview::check(NodeID id, Digest digest) const {
  auto it = expected.find(id);
  if (it == expected.end() ? reproduce : it->second != digest)
    throw Error("nonreproducible", "object differs from release evidence", id.str());
}

std::optional<Runner::ObjectPins> ObjectReview::selection(Engine &engine, NodeID root,
                                                          unsigned jobs) const {
  if (reproduce)
    return expected;
  if (expected.empty())
    return {};
  // Runner pins are total for the submitted closure. Bind all units once
  // even when the policy only reviewed some of the callees.
  Runner::ObjectPins pins;
  for (auto &unit : compileUnits(engine, root, jobs, UnitOutput::DigestOnly)) {
    check(unit.id, unit.digest);
    pins.emplace(unit.id, unit.digest);
  }
  return pins;
}

std::optional<Digest> Report::reviewedShader(std::string_view stage, NodeID subject) const {
  if (!ok() || target)
    throw Error("policy", "shader review requires a successful snapshot check");
  if (!required.requiresTranslation())
    return {};
  auto found = shaders.find(std::string(stage));
  if (found == shaders.end() || !found->second.contains(subject))
    throw Error("policy", "missing " + std::string(stage) + " translation review",
                subject.str());
  return found->second.at(subject);
}

ObjectReview Report::reviewedObjects() const {
  if (!ok() || target)
    throw Error("policy", "object review requires a successful snapshot check");
  if (required.requiresTranslation() && !required.requiresObjectValidation() &&
      !required.requiresTranslation("llvm_ir"))
    throw Error("policy", "no translation review for CPU execution");
  if (!required.global().contains(Requirement::Reproduce))
    return {false, translations};
  ObjectReview review{true};
  for (const auto &item : artifacts) {
    auto id = NodeID::parse(item.at("subject").string());
    auto digest = Digest::parse(item.at("object").string());
    if (!review.expected.emplace(id, digest).second)
      throw Error("nonreproducible", "duplicate artifact review", id.str());
  }
  for (auto &[id, digest] : translations)
    review.check(id, digest);
  return review;
}

BrowserReview Report::reviewedBrowser(bool webgpu) const {
  if (!ok() || target)
    throw Error("policy", "browser review requires a successful snapshot check");
  if (required.global().contains(Requirement::Reproduce))
    throw Error("policy", "native object reproduction does not cover WebAssembly");
  if (!required.requiresTranslation())
    return {};
  if (linked.empty())
    throw Error("policy", "CPU translation validation does not cover WebAssembly");
  if (webgpu && !shaders.contains("webgpu"))
    throw Error("policy", "WebAssembly validation alone does not check the WebGPU shader");
  return {true, linked, webgpu ? shaders.at("webgpu") : Runner::ObjectPins{}};
}

void BrowserReview::requireEntry(NodeID id) const {
  if (required && (!linked.contains(id) || (!shaders.empty() && !shaders.contains(id))))
    throw Error("policy", "missing translation review for this browser entry", id.str());
}

void BrowserReview::check(const BrowserModule &module) const {
  if (!required)
    return;
  if (module.images.empty())
    throw Error("policy", "missing browser entry");
  auto kernels = shaders.empty() ? Runner::ObjectPins{} : module.shaderArtifacts();
  for (auto &[id, image] : module.images) {
    requireEntry(id);
    if (!shaders.empty() && kernels.at(id) != shaders.at(id))
      throw Error("nonreproducible", "published WGSL differs from validated shader",
                  id.str());
    auto bytes = std::string_view(module.bytes);
    if (image.offset > bytes.size() || image.length > bytes.size() - image.offset ||
        hash("blob", bytes.substr(image.offset, image.length)) != linked.at(id))
      throw Error("nonreproducible", "published wasm differs from validated module",
                  id.str());
  }
}

Value statistics(const Engine &engine, bool verbose) {
  uint64_t validations = 0, executed = 0, reused = 0, hits = 0, checks = 0, compilations = 0;
  uint64_t testsReused = 0;
  Object queries;
  for (const auto &[name, s] : engine.statistics()) {
    validations += s.validations;
    executed += s.executions;
    reused += s.reused;
    hits += s.memoryHits;
    if (name == "run_test")
      testsReused = s.reused;
    if (name == "compile" || name == "simd" || name == "wasm_object" ||
        name == "wasm_bridge" || name == "metal" || name == "wgsl")
      compilations += s.executions;
    if (name == "type_check" || name == "type_layout" || name == "constant_value" ||
        name == "check_module" || name == "verify_contract" || name == "verify_proof" ||
        name == "discover_invariants" || name == "invariant_candidate" ||
        name == "validate_translation" || name == "validate_task_entry" ||
        name == "verify_temporal" || name == "reachable_states" ||
        name == "verify_crash_consistency" || name == "finite_step" ||
        name == "verify_transactions" || name == "verify_distributed" ||
        name == "certificate" || name == "portable_theorem" || name == "derive_certificate" ||
        name == "check_certificate" || name == "spec_adequacy" || name == "verify_behavior" ||
        name == "check_optimization" || name == "profile_equivalence" ||
        name == "check_derivative" || name == "generic_theorem" || name == "algebraic_law" ||
        name == "specialization" || name == "resource_summary" || name == "library_bounds" ||
        name == "classification_scope" || name == "obligation_summary" ||
        name == "obligation_shape" || name == "equivalence" || name == "reproduce")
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
      {"external_calls", engine.events("external_call")},
      {"external_replayed", engine.events("external_replayed")},
      {"compilation_executions", compilations + engine.events("reproduction_compile")},
      {"test_executions", engine.events("test_execution")},
      {"test_reused", testsReused},
      {"test_cases", engine.events("test_case")},
      {"test_template_hits", engine.events("test_template_hits")},
      {"test_template_fallbacks", engine.events("test_template_fallbacks")},
      {"test_template_startup_failures", engine.events("test_template_startup_failures")},
      {"test_worker_processes", engine.events("test_worker_processes")},
      {"test_activations", engine.events("test_activations")},
      {"test_worker_start_nanos", engine.events("test_worker_start_nanos")},
      {"test_link_nanos", engine.events("test_link_nanos")},
      {"test_transfer_nanos", engine.events("test_transfer_nanos")},
      {"test_worker_setup_nanos", engine.events("test_worker_setup_nanos")},
      {"test_worker_response_nanos", engine.events("test_worker_response_nanos")},
      {"test_worker_exit_nanos", engine.events("test_worker_exit_nanos")},
      {"test_result_validation_nanos", engine.events("test_result_validation_nanos")},
      {"test_fixture_bytes", engine.events("test_fixture_bytes")},
      {"verification_executions", checks + engine.events("obligation_walk")},
      {"query_executions", executed},
      {"query_reused", reused},
      {"cache_validations", validations},
      {"memory_hits", hits}};
  if (auto it = engine.statistics().find("obligation_summary");
      it != engine.statistics().end() && (it->second.executions || it->second.reused)) {
    result["obligation_summary_executions"] = it->second.executions;
    result["obligation_summary_reused"] = it->second.reused;
  }
  if (engine.events("task_groups"))
    for (auto name : {"task_groups", "parallel_groups", "tasks_started", "tasks_cancelled",
                      "tasks_skipped"})
      result[name] = engine.events(name);
  if (engine.events("obligation_walk"))
    result["obligation_walks"] = engine.events("obligation_walk");
  if (verbose)
    result["queries"] = std::move(queries);
  if (verbose && engine.events("cache_reader"))
    result["parallel_cache_readers"] = engine.events("cache_reader");
  if (engine.events("validation_link"))
    result["validation_links"] = engine.events("validation_link");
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
  if (verbose) {
    observations.insert(observations.end(), analyses.begin(), analyses.end());
    observations.insert(observations.end(), artifacts.begin(), artifacts.end());
  }
  Object result{
      {"ok", ok()},
      {"checked", checked},
      {"obligations", evidence.size() + artifacts.size() + analyses.size() + budgets.size()},
      {"results", std::move(observations)},
      {"diagnostics", diagnostics},
      {"stats", statistics(engine, verbose)},
      {"snapshot", engine.view().digest().hex()}};
  if (!required.budgets().empty()) {
    result["budgets"] = budgets;
    result["budget_checks"] = budgets.size();
  }
  if (target)
    result["target"] = target->str();
  else {
    required.identify(result);
    if (!required.analyses().empty())
      result["analysis_checks"] = analyses.size();
    if (required.global().contains(Requirement::Reproduce))
      result["reproducible_artifacts"] = artifacts.size();
  }
  return result;
}

Evidence checkObligation(Engine &engine, NodeID obligation) {
  const auto &node = engine.view().at(obligation);
  if (node.kind != NodeKind::Test && node.kind != NodeKind::Contract &&
      node.kind != NodeKind::Proof)
    throw Error("verification", "expected a test, contract or proof", obligation.str());
  return evaluate(engine.run(obligationQuery(node.kind), obligation), node);
}

std::optional<Evidence> cachedEvidence(Engine &engine, NodeID obligation) {
  if (!engine.readOnly())
    throw Error("cache_mode", "evidence inspection requires a read-only engine");
  auto *node = engine.view().find(obligation);
  if (!node || (node->kind != NodeKind::Test && node->kind != NodeKind::Contract &&
                node->kind != NodeKind::Proof))
    return std::nullopt;
  try {
    return checkObligation(engine, obligation);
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
  if (TypeDefinition::accepts(snapshot.at(target)) || Constant::accepts(snapshot.at(target)))
    return {};
  if (kind != NodeKind::Function)
    throw Error("verification", "expected a function, type, typed constant or obligation",
                target.str());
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
// Check externally reviewed identities on the exact view before launching any
// test or reproducing an artifact. A revision pin on a proof request would
// only pin the referenced UUID, so pin the statement itself instead.
void checkPins(Report &report, const Snapshot &snapshot, const ExportTable &exports) {
  const auto &policy = report.required;
  if (auto expected = policy.publicInterface();
      expected && (exports.names.empty() || *expected != exports.digest))
    report.diagnostics.push_back(diagnostic(
        Error("interface_mismatch", "public interface differs from publication policy")));
  for (const auto &[id, revision] : policy.pins()) {
    const auto *node = snapshot.find(id);
    if (!node || (node->kind != NodeKind::Test && node->kind != NodeKind::Contract) ||
        node->revision != revision) {
      auto info = diagnostic(Error("pin_mismatch",
                                   "required test or contract revision missing", id.str()))
                      .object();
      info["expected"] = revision.hex();
      if (node)
        info["actual"] = node->revision.hex();
      report.diagnostics.push_back(std::move(info));
    }
  }
  for (const auto &rule : policy.analyses()) {
    auto *node = snapshot.find(rule.id);
    auto expected = rule.contract() ? NodeKind::Contract : NodeKind::Function;
    if (!node || node->kind != expected)
      report.diagnostics.push_back(diagnostic(
          Error("missing_subject",
                "expected " + std::string(name(expected)) + " for " + rule.operation,
                rule.id.str())));
  }
  for (const auto &[id, checks] : policy.subjects()) {
    const auto *node = snapshot.find(id);
    if (!node || node->kind != NodeKind::Function)
      report.diagnostics.push_back(
          diagnostic(Error("missing_subject", "policy requires this function", id.str())));
  }
}

Report resolve(Engine &engine, const EvidencePolicy &required, unsigned jobs,
               std::optional<NodeID> target, const EvidencePolicy &launchPolicy,
               bool requireApplicationTests = false) {
  Report report{required, 0, {}, {}, {}, target};
  bool hasIntegration = false;
  const auto &global = required.global();
  std::set<NodeID> untested, unproven, integration;
  std::vector<QueryRequest> functions, obligations;
  std::optional<detail::CheckPlan> plan;
  const auto &snapshot = engine.view();
  try {
    (void)packages::installed(snapshot);
    library::validate(snapshot);
  } catch (const Error &e) {
    report.diagnostics.push_back(diagnostic(e));
    return report;
  }
  if (target) {
    if (TypeDefinition::accepts(snapshot.at(*target)))
      functions.push_back({"type_layout", *target});
    if (Constant::accepts(snapshot.at(*target)))
      functions.push_back({"constant_value", *target});
    if (snapshot.at(*target).kind == NodeKind::Function)
      functions.push_back({"type_check", *target});
    for (auto id : obligationsFor(snapshot, *target))
      obligations.push_back({obligationQuery(snapshot.at(id).kind), id});
  } else {
    try {
      auto exports = publicExports(engine);
      if (required.digest())
        checkPins(report, snapshot, exports);
    } catch (const Error &e) {
      report.diagnostics.push_back(diagnostic(e));
    }
    if (required.digest() && !report.diagnostics.empty())
      return report;
    for (auto id : snapshot.select({NodeKind::Type}))
      if (TypeDefinition::accepts(snapshot.at(id)))
        functions.push_back({"type_layout", id});
    for (auto id : detail::typedConstants(engine))
      functions.push_back({"constant_value", id});
    plan.emplace(engine);
    report.checked = plan->carried();
    engine.event("type_checks_carried", plan->carried());
    for (auto id : plan->work)
      functions.push_back({"type_check", id});
    if (requireApplicationTests || global.contains(Requirement::Unit) ||
        global.contains(Requirement::Contract) ||
        (required.digest() && global.contains(Requirement::Reproduce))) {
      auto ids = snapshot.select({NodeKind::Function});
      if (required.digest() && ids.empty())
        report.diagnostics.push_back(
            diagnostic(Error("missing_subject", "policy requires functions")));
      if (requireApplicationTests || global.contains(Requirement::Unit))
        untested.insert(ids.begin(), ids.end());
      if (global.contains(Requirement::Contract))
        unproven.insert(ids.begin(), ids.end());
    }
    for (const auto &[id, checks] : required.subjects()) {
      if (checks.contains(Requirement::Unit))
        untested.insert(id);
      if (checks.contains(Requirement::Contract))
        unproven.insert(id);
      if (checks.contains(Requirement::Integration))
        integration.insert(id);
    }
    for (auto id : snapshot.select({NodeKind::Test, NodeKind::Contract, NodeKind::Proof}))
      obligations.push_back({obligationQuery(snapshot.at(id).kind), id});
  }
  // First enforce the launcher's public pins. Any evidence referred to by
  // the manifest may need to run an ordinary test in its worker.
  try {
    library::checkResolutions(engine, launchPolicy, target);
    if (!target) {
      for (auto id : snapshot.select({NodeKind::Operation}))
        if (library::is(snapshot.at(id), library::Generic))
          (void)engine.run("generic_theorem", id);
    } else if (library::is(snapshot.at(*target), library::Generic)) {
      (void)engine.run("generic_theorem", *target);
    }
  } catch (const Error &error) {
    report.diagnostics.push_back(diagnostic(error));
    return report;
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
        integration.erase(functions[i].id);
        report.diagnostics.push_back(diagnostic(e));
      }
    }
    if (plan && reusable && report.diagnostics.empty())
      plan->publishCoverage(snapshot);
  }
  auto observations = engine.runMany(obligations, jobs);
  for (size_t i = 0; i < obligations.size(); ++i) {
    auto id = obligations[i].id;
    const auto &node = engine.view().at(id);
    try {
      report.evidence.push_back(evaluate(observations[i].get(), node));
      if (node.kind == NodeKind::Test) {
        const auto *suite = node.payload.find("suite");
        if (suite && suite->string() == "integration") {
          hasIntegration = true;
          integration.erase(report.evidence.back().subject);
        } else if (!suite || suite->string() == "unit")
          untested.erase(report.evidence.back().subject);
      } else if (node.kind == NodeKind::Contract)
        unproven.erase(report.evidence.back().subject);
    } catch (const Error &e) {
      report.diagnostics.push_back(diagnostic(e.atNode(id.str())));
    }
  }
  for (auto id : untested)
    report.diagnostics.push_back(
        diagnostic(Error("missing_test", "function requires a test", id.str())));
  for (auto id : unproven)
    report.diagnostics.push_back(diagnostic(
        Error("missing_contract", "function requires a verified contract", id.str())));
  for (auto id : integration)
    report.diagnostics.push_back(diagnostic(
        Error("missing_integration", "function requires an integration test", id.str())));
  if (global.contains(Requirement::Integration) && !hasIntegration)
    report.diagnostics.push_back(
        diagnostic(Error("missing_integration", "policy requires an integration test")));
  if (!target && report.ok() && !required.analyses().empty())
    detail::checkAnalyses(engine, report);
  if (global.contains(Requirement::Reproduce) && report.ok()) {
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
        if (auto pin = report.translations.find(functions[i].id);
            pin != report.translations.end() && pin->second != object)
          throw Error("nonreproducible", "translation and reproduction disagree",
                      functions[i].id.str());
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
  if (!target && report.ok())
    for (const auto &rule : required.budgets()) {
      auto observation = detail::engineering::check(engine, rule);
      if (rule.required() && observation.at("status") != "passed") {
        auto message = "required engineering budget was " + observation.at("status").string();
        report.diagnostics.push_back(
            diagnostic(Error("engineering_budget", message, rule.id.str())));
      }
      report.budgets.push_back(std::move(observation));
    }
  return report;
}
} // namespace

Report verify(Engine &engine, const EvidencePolicy &required, unsigned jobs) {
  return resolve(engine, required, jobs, {}, required);
}

Report detail::verifyReleaseStage(Engine &engine, const EvidencePolicy &launchPolicy,
                                  unsigned jobs) {
  EvidencePolicy release = Policy::Release;
  const auto &floor = release.global();
  const auto &launch = launchPolicy.global();
  if (std::ranges::includes(launch, floor))
    return verify(engine, launchPolicy, jobs);
  if (!launchPolicy.digest() && std::ranges::includes(floor, launch))
    return resolve(engine, release, jobs, {}, launchPolicy);
  auto requirements = launch;
  requirements.insert(floor.begin(), floor.end());
  auto document = launchPolicy.value();
  document["require"] = describeRequirements(requirements);
  return resolve(engine, EvidencePolicy::parse(document), jobs, {}, launchPolicy);
}

Report detail::verifyApplication(Engine &engine, const EvidencePolicy &launchPolicy,
                                 unsigned jobs) {
  return resolve(engine, launchPolicy, jobs, {}, launchPolicy, true);
}

Report verifyTarget(Engine &engine, NodeID target, unsigned jobs,
                    const EvidencePolicy &launchPolicy) {
  return resolve(engine, Policy::Default, jobs, target, launchPolicy);
}

void authorize(const Snapshot &base, const Snapshot &candidate, Access access) {
  detail::authorizeEdit(base, candidate, access, nullptr);
}

void detail::authorizeEdit(const Snapshot &base, const Snapshot &candidate, Access access,
                           Store *cache) {
  if (access == Access::Specification)
    return;
  auto changed = candidate.changesFrom(base);
  for (auto id : changed) {
    if (id == packages::lockID())
      rejectChange(id, "package installation");
    auto *old = base.find(id);
    auto *node = candidate.find(id);
    if (!old) {
      if (node && (Module::accepts(*node) || library::reserved(node->payload)))
        rejectChange(id, "export or semantic specification creation");
      continue;
    }
    if (node && node->revision == old->revision)
      continue;
    if (!node)
      rejectChange(id, "removal");
    if (old->kind != NodeKind::Function || node->kind != NodeKind::Function)
      rejectChange(id, "specification change");
    if (assertionChanges(old->payload.at("body"), node->payload.at("body"),
                         Effects::parse(old->payload.at("effects")).memory)
            .removed)
      rejectChange(id, "assertion removal, change or relocation");
    for (auto facet : {DependencyKind::Interface, DependencyKind::Contract,
                       DependencyKind::Effect, DependencyKind::Layout, DependencyKind::ABI,
                       DependencyKind::Resource, DependencyKind::Environment})
      if (old->fingerprint(facet) != node->fingerprint(facet))
        rejectChange(id, "change to " + std::string(name(facet)));
  }
  auto sensitive = detail::assertionEdits(base, candidate, changed, cache);
  if (!sensitive.empty())
    rejectChange(*sensitive.begin(), "change to an assertion dependency");
}
} // namespace graphc
