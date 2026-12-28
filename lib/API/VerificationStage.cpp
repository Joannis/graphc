#include "../Verification/Analysis.h"
#include "Internal.h"
#include "Mutation.h"

namespace graphc::api {
namespace {
constexpr std::string_view StageFormat = "graphc.verification-stage/1";
constexpr size_t MaxAffectedNodes = 256;

std::string_view structuralQuery(const Node &node) {
  if (node.kind == NodeKind::Function)
    return "type_check";
  if (TypeDefinition::accepts(node))
    return "type_layout";
  if (Constant::accepts(node))
    return "constant_value";
  return {};
}

std::vector<NodeID> affectedNodes(const Snapshot &snapshot, NodeID subject,
                                  const InvocationControl &control) {
  std::set<NodeID> seen{subject};
  std::vector<NodeID> nodes{subject};
  for (size_t i = 0; i < nodes.size(); ++i) {
    control.check();
    for (auto edge : snapshot.incoming(nodes[i])) {
      if (!seen.insert(edge.target).second)
        continue;
      if (nodes.size() == MaxAffectedNodes)
        throw Error("limit", "more than 256 affected nodes; use integration verification",
                    subject.str());
      nodes.push_back(edge.target);
    }
  }
  return nodes;
}

Object affected(Engine &engine, NodeID subject, bool verbose, Array &observations,
                Array &evidencePins) {
  const auto &snapshot = engine.view();
  auto selected = affectedNodes(snapshot, subject, engine.invocation());
  Object report{{"scanned", selected.size()}};
  auto run = [&](auto check, NodeID node) {
    try {
      return check(snapshot.at(node));
    } catch (const Error &error) {
      engine.invocation().check();
      observations.emplace_back(diagnostic(error.atNode(node.str())));
      return false;
    }
  };
  bool passed = true;
  for (auto node : selected)
    passed &= run(
        [&](const Node &source) {
          if (auto query = structuralQuery(source); !query.empty()) {
            auto check = engine.run(query, node);
            evidencePins.emplace_back(Array{node.str(), check.output.hex()});
          }
          return true;
        },
        node);
  size_t tests = 0;
  for (auto node : selected) {
    if (snapshot.at(node).kind != NodeKind::Test)
      continue;
    ++tests;
    passed &= run(
        [&](const Node &) {
          auto evidence = checkObligation(engine, node);
          auto value = evidence.value().object();
          if (!verbose && evidence.status == Status::Passed)
            value.erase("details");
          observations.emplace_back(std::move(value));
          evidencePins.emplace_back(
              Array{node.str(), evidence.key.hex(), evidence.output.hex()});
          return evidence.status == Status::Passed;
        },
        node);
  }
  report["ok"] = passed;
  report["tests"] = tests;
  return report;
}

Value finish(Object result, const Value &args, Array observations = {}) {
  return paginate(std::move(observations), args, std::move(result));
}
} // namespace

Value verificationStage(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                        const Value &args, const std::atomic<bool> *cancel,
                        std::chrono::steady_clock::time_point deadline) {
  const auto &stage = args.at("stage").string();
  const bool scoped = stage == "structural" || stage == "affected" || stage == "adversarial";
  if (!scoped && stage != "integration" && stage != "release")
    throw Error("field",
                "expected structural, affected, integration, adversarial or release");
  const bool draft = args.find("tx");
  if (draft == bool(args.find("snapshot")) || (draft && stage == "release"))
    throw Error("view", stage == "release" ? "release verification requires snapshot"
                                           : "choose an explicit snapshot or tx");
  if (scoped != bool(args.find("id")))
    throw Error("field", scoped ? "this stage requires a subject id"
                                : "this stage checks the whole view");
  auto expected = Digest::parse(args.at("revision").string());
  const auto revision = snapshot.digest();
  Object result{{"format", StageFormat}, {"stage", stage}, {"snapshot", revision.hex()}};
  if (!draft)
    result["commit"] = snapshot.id();
  std::optional<NodeID> subject;
  if (scoped) {
    subject = id(args);
    result["id"] = subject->str();
  }
  if (expected != revision) {
    result["status"] = "stale";
    result["requested_revision"] = expected.hex();
    return finish(std::move(result), args);
  }
  if (!flag(args, "run")) {
    result["status"] = "pending";
    return finish(std::move(result), args);
  }

  const InvocationControl control{cancel, deadline};
  Engine engine(store, snapshot, options.cache, control);
  const bool verbose = flag(args, "verbose");
  Object report;
  Array observations, evidencePins;
  Value stats;
  bool checksWorked = false;
  try {
    control.check();
    if (stage == "structural") {
      auto query = structuralQuery(snapshot.at(*subject));
      if (query.empty())
        throw Error("type", "expected a function, declared type or typed constant",
                    subject->str());
      registerSemantics(engine);
      const auto item = engine.run(query, *subject);
      observations.emplace_back(Object{
          {"id", subject->str()}, {"status", "checked"}, {"digest", item.output.hex()}});
      evidencePins.emplace_back(item.output.hex());
      report["ok"] = true;
    } else if (stage == "adversarial") {
      report = adversarialVerification(store, snapshot, options, *subject, control).object();
      checksWorked = report.at("equivalence_stats").at("executed").unsignedInteger() > 0;
      evidencePins = Array{report.at("items"), report.at("counts")};
      stats = std::move(report.at("stats"));
      report.erase("stats");
    } else {
      registerVerification(engine, options.target, options.runner, options.solver);
      if (stage == "affected") {
        (void)snapshot.at(*subject);
        report = affected(engine, *subject, verbose, observations, evidencePins);
      } else {
        auto reviewed = stage == "release"
                            ? detail::verifyReleaseStage(engine, options.policy, options.jobs)
                            : verify(engine, options.policy, options.jobs);
        const bool requireReusable = stage == "release" && reviewed.ok();
        for (const auto &item : reviewed.evidence) {
          if (requireReusable && !item.reusable)
            throw Error("release_policy", "release evidence is not reusable",
                        item.obligation.str());
          evidencePins.emplace_back(
              Array{item.obligation.str(), item.key.hex(), item.output.hex()});
        }
        evidencePins.emplace_back(reviewed.analyses);
        evidencePins.emplace_back(reviewed.artifacts);
        evidencePins.emplace_back(reviewed.budgets);
        report = reviewed.value(engine, verbose).object();
        boundReport(report, args);
        stats = std::move(report.at("stats"));
        report.erase("stats");
      }
    }
    control.check();
  } catch (const Error &error) {
    // Let MCP settle an interrupted task as cancelled even if the worker has
    // already reaped its child by the time the cancellation handler returns.
    if (error.code == "cancelled" && cancel && cancel->load(std::memory_order_relaxed))
      throw;
    if (error.code == "cancelled" || error.code == "timeout") {
      result["status"] = error.code;
      result["diagnostic"] = diagnostic(error);
      result["stats"] = statistics(engine, verbose);
      return finish(std::move(result), args);
    }
    report = Object{{"ok", false}, {"diagnostic", diagnostic(error)}};
  }

  if (stats.isNull())
    stats = statistics(engine, verbose);
  checksWorked |= stats.at("query_executions").unsignedInteger() > 0;
  result["status"] = !report.at("ok").boolean() ? "failed"
                     : checksWorked             ? "executed"
                                                : "reused";
  if (report.at("ok").boolean()) {
    const auto environment = Object{{"target", options.target.identity()},
                                    {"runner", options.runner.identity()},
                                    {"launch_policy", options.policy.value()},
                                    {"solver_timeout_ms", options.solver.timeoutMs},
                                    {"solver_resource_limit", options.solver.resourceLimit},
                                    {"semantics", SemanticsVersion}};
    result["observation"] =
        hash(StageFormat,
             encode(Array{stage, revision.hex(), subject ? Value(subject->str()) : Value{},
                          environment, std::move(evidencePins)}))
            .hex();
  }
  result["report"] = std::move(report);
  result["stats"] = std::move(stats);
  return finish(std::move(result), args, std::move(observations));
}
} // namespace graphc::api
