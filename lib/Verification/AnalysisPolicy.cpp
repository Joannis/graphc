#include "Analysis.h"
#include "AnalysisQueries.h"
#include "graphc/Semantics/Tasks.h"
#include <algorithm>

namespace graphc {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("policy", std::move(message));
}
void fields(const Value &data, std::initializer_list<std::string_view> names) {
  for (auto &[key, value] : data.object())
    require(std::ranges::find(names, key) != names.end(),
            "unsupported analysis requirement field " + key);
}
} // namespace

AnalysisRule AnalysisRule::parse(const Value &value) {
  fields(value, {"id", "op", "request", "references"});
  AnalysisRule rule{NodeID::parse(value.at("id").string()),
                    value.at("op").string(),
                    detail::analysisParameters(value),
                    {}};
  auto &request = rule.request;
  auto &op = rule.operation;
  require(encode(value).size() <= 128 * 1024, "analysis rule exceeds 128 KiB");
  if (op == "graph.certificate") {
    require(request.isNull(), "require a complete certificate without a request mode");
  } else if (op == "graph.verify_behavior") {
    require(!request.isNull() && request.find("ensures"), "behavior requires ensures");
    fields(request, {"requires", "ensures", "covers"});
  } else if (op == "graph.adequacy" || op == "graph.validate_translation") {
    if (!request.isNull()) {
      if (op == "graph.adequacy")
        fields(request, {"intent"});
      else {
        fields(request, {"requires", "stage"});
        if (auto *stage = request.find("stage"))
          require(std::ranges::find(TranslationStages, stage->string()) !=
                      TranslationStages.end(),
                  "unknown translation stage");
      }
    }
  } else {
    require(op == "graph.verify_temporal" || op == "graph.verify_distributed" ||
                op == "graph.verify_crash_consistency" || op == "graph.verify_transactions",
            "unsupported policy analysis: " + op);
    require(!request.isNull() && request.find("initial"),
            "analysis requires an initial state");
    if (op == "graph.verify_temporal") {
      if (auto *method = request.find("method"); method && *method == "induction") {
        fields(request, {"method", "initial", "enabled", "invariant", "transition"});
        require(request.find("invariant"), "induction requires an invariant");
      } else {
        require(!method || *method == "explicit", "unexpected temporal method");
        fields(request, {"method", "initial", "events", "enabled", "max_states",
                         "max_transitions", "depth", "invariant", "transition", "eventually",
                         "recurrently", "response", "fair_events"});
      }
    } else {
      if (op == "graph.verify_transactions") {
        fields(request, {"initial", "requests", "clients", "specification", "isolation",
                         "max_faults", "attempts", "require_completion", "invariant",
                         "transition", "retry", "covers", "max_states", "max_transitions"});
        require(request.find("requests"), "transaction analysis needs requests");
      } else if (op == "graph.verify_distributed") {
        fields(request, {"initial", "messages", "peers", "observe", "specification",
                         "consistency", "attempts", "copies", "loss", "max_losses",
                         "require_delivery", "window", "max_states", "max_transitions"});
        require(request.find("messages"), "distributed analysis needs messages");
      } else {
        fields(request,
               {"initial", "observe", "specification", "recover", "requests", "atomic_bytes",
                "repeat", "max_states", "max_transitions", "max_images"});
        require(request.find("observe"), "persistence analysis needs an observer");
        if (auto *recover = request.find("recover"))
          (void)NodeID::parse(recover->string());
      }
      if (op != "graph.verify_transactions")
        require(request.find("specification"), "analysis requires a specification");
      if (request.find("specification"))
        require(value.find("references"), "pin the specification and any observer closure");
      for (auto role : {"specification", "observe"}) {
        if (auto *target = request.find(role)) {
          (void)NodeID::parse(target->string());
          const auto &refs = value.at("references");
          require(refs.find(role), "missing reference pin for " + std::string(role));
          rule.references.emplace(role, Digest::parse(refs.at(role).string()));
        }
      }
    }
  }
  if (auto *refs = value.find("references"))
    require(!rule.references.empty() && refs->object().size() == rule.references.size(),
            "unexpected reference pin");
  return rule;
}

bool AnalysisRule::contract() const {
  return operation == "graph.certificate" || operation == "graph.adequacy";
}

Object AnalysisRule::value() const {
  Object data{{"op", operation}, {"id", id.str()}};
  if (!request.isNull())
    data["request"] = request;
  if (!references.empty()) {
    Object pins;
    for (auto &[role, pin] : references)
      pins[role] = pin.hex();
    data["references"] = std::move(pins);
  }
  return data;
}

std::set<NodeID> EvidencePolicy::analysisRoots() const {
  std::set<NodeID> roots;
  for (auto &rule : rules) {
    roots.insert(rule.id);
    if (!rule.request.isNull())
      for (auto role : {"specification", "observe", "recover"})
        if (auto *ref = rule.request.find(role))
          roots.insert(NodeID::parse(ref->string()));
  }
  return roots;
}

static std::string_view translationStage(const AnalysisRule &rule) {
  if (rule.operation != "graph.validate_translation")
    return {};
  if (!rule.request.isNull() && rule.request.find("stage"))
    return rule.request.at("stage").string();
  return "llvm_ir";
}
bool EvidencePolicy::requiresTranslation(std::string_view stage) const {
  return std::ranges::any_of(rules, [stage](const AnalysisRule &rule) {
    auto part = translationStage(rule);
    return !part.empty() && (stage.empty() || stage == part);
  });
}

static bool machineRule(const AnalysisRule &rule) {
  auto stage = translationStage(rule);
  return stage == "object" || stage == "backend" || stage == "program" ||
         stage == "metal_checked";
}

bool EvidencePolicy::requiresObjectValidation() const {
  return std::ranges::any_of(rules, machineRule);
}

// Model and theorem queries remain independent of the launch policy. Only
// a verified answer for this exact subject, request and reviewed references
// discharges the rule. Exhaustion and unsupported fragments deny publication.
void detail::checkAnalyses(Engine &engine, Report &report) {
  for (auto &rule : report.required.analyses())
    checkAnalysis(engine, report, rule);
}

void detail::checkAnalysis(Engine &engine, Report &report, const AnalysisRule &rule) {
  Object item{{"kind", "analysis"},
              {"op", rule.operation},
              {"subject", rule.id.str()},
              {"rule", hash("analysis-rule/1", encode(rule.value())).hex()}};
  try {
    auto result = engine.run(analysisQuery(rule.operation), rule.id, rule.request);
    auto observation = decode(result.bytes);
    auto &status = observation.at("status").string();
    auto required = rule.operation == "graph.adequacy" ? "determinate" : "proven";
    item["key"] = hash("verification", result.identity.hex() + result.inputs.hex()).hex();
    item["evidence"] = result.output.hex();
    item["status"] = status;
    item["reusable"] = result.reusable;
    for (auto name : {"theorem",
                      "digest",
                      "reason",
                      "stage",
                      "method",
                      "boundary",
                      "statement",
                      "closure",
                      "external_sites",
                      "provider_checked",
                      "external_model",
                      "memory_commands",
                      "memory_model",
                      "runtime_checked",
                      "scheduler_checked",
                      "checked_wrappers",
                      "failed_task",
                      "coverage",
                      "gaps",
                      "induction",
                      "obligation",
                      "update",
                      "lane"})
      if (auto *detail = observation.find(name))
        item[name] = *detail;
    if (status != required || !result.reusable) {
      // An observed object-stage result is not accepted reusable evidence.
      // Keep that distinction explicit on a rejected rule.
      if (rule.operation == "graph.validate_translation") {
        if (auto *checked = observation.find("machine_code_checked"))
          item["observed_machine_code_checked"] = *checked;
        if (auto *checks = observation.find("checks"))
          item["observed_checks"] = *checks;
      }
      // Detached app checks may be the only way to inspect an edit that
      // cannot be admitted. Return a bounded witness with the rejected rule.
      if (auto *witness = observation.find("counterexample")) {
        auto size = encode(*witness).size();
        if (size <= 32 * 1024)
          item["counterexample"] = *witness;
        else
          item["counterexample_bytes"] = size;
      }
      throw Error("analysis_failed",
                  rule.operation + " requires " + required + " with reusable evidence",
                  rule.id.str());
    }
    auto stage = translationStage(rule);
    if (!stage.empty() && observation.find("task_group")) {
      auto plan = taskSchedule(engine.view(), rule.id);
      if (plan.isNull() || Value(describeTasks(plan)) != observation.at("task_group"))
        throw Error("nonreproducible", "task schedule differs from translation evidence",
                    rule.id.str());
      item["task_group"] = observation.at("task_group");
    }
    if (auto kernel = deviceTranslation(stage); !kernel.empty()) {
      require(observation.at("gpu_mlir_checked").boolean(), "missing GPU module validation");
      auto check = [&](std::string_view query, std::string_view field) {
        auto pin = Digest::parse(observation.at(field).string());
        if (engine.run(query, rule.id).output != pin)
          throw Error("nonreproducible", "device code differs from translation evidence",
                      rule.id.str());
        item[std::string(field)] = pin.hex();
        return pin;
      };
      auto digest = check("gpu_mlir", "gpu_mlir");
      if (kernel != "gpu_mlir")
        digest = check(kernel, "kernel");
      auto [it, inserted] = report.shaders[std::string(stage)].emplace(rule.id, digest);
      require(inserted || it->second == digest, "inconsistent shader proofs");
      item["restricted_domain"] = bool(rule.request.find("requires"));
      item["device_binary_checked"] = false;
      item["numeric_semantics"] = observation.at("numeric_semantics");
    }
    const auto &proof = stage == "metal_checked" || stage == "webgpu"
                            ? observation.at("reference")
                            : observation;
    if (&proof != &observation) {
      require(proof.at("status") == "proven", "unproven dispatch reference");
      item["reference"] = proof.at("artifact");
    }
    if (stage == "wasm" || stage == "webgpu") {
      require(proof.at("linked_module_checked").boolean(), "missing module validation");
      auto artifact = Digest::parse(proof.at("linked_module").string());
      auto [it, inserted] = report.linked.emplace(rule.id, artifact);
      if ((!inserted && it->second != artifact) ||
          engine.run("wasm_link", rule.id).output != artifact)
        throw Error("nonreproducible", "linked module differs from translation evidence",
                    rule.id.str());
      item["linked_module_checked"] = true;
      item["linked_module"] = artifact.hex();
      item["checked_units"] = proof.at("modules").array().size();
      item["restricted_domain"] = bool(rule.request.find("requires"));
    }
    if (machineRule(rule)) {
      require(proof.at("machine_code_checked").boolean(), "missing object validation result");
      const auto &units = proof.at("modules");
      std::set<NodeID> seen;
      for (auto &unit : units.array()) {
        auto id = NodeID::parse(unit.at("id").string());
        auto artifact = Digest::parse(unit.at("artifact").string());
        auto [it, inserted] = report.translations.emplace(id, artifact);
        if (!seen.insert(id).second || (!inserted && it->second != artifact) ||
            engine.run("compile", id).output != artifact)
          throw Error("nonreproducible", "object differs from translation evidence",
                      id.str());
      }
      require(seen.contains(rule.id), "missing translation subject");
      item["machine_code_checked"] = true;
      item["checked_units"] = seen.size();
      item["object_set"] = hash("translation-objects/1", encode(units)).hex();
      item["restricted_domain"] = bool(rule.request.find("requires"));
    }
    for (auto &[role, expected] : rule.references) {
      auto &actual = observation.at(role);
      if (actual != expected.hex()) {
        item["role"] = role;
        item["actual"] = actual;
        item["expected"] = expected.hex();
        throw Error("reference_mismatch", "reviewed " + role + " closure changed",
                    rule.id.str());
      }
    }
    report.analyses.emplace_back(std::move(item));
  } catch (const Error &e) {
    auto error = diagnostic(e.atNode(rule.id.str())).object();
    error.insert(item.begin(), item.end());
    report.diagnostics.emplace_back(std::move(error));
  }
}
} // namespace graphc
