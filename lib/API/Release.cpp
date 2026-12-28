#include "graphc/API/Release.h"
#include "SourceBuild.h"
#include "graphc/Graph/Archive.h"
#include "graphc/Verification/Library.h"
#include <algorithm>

namespace graphc::release {
namespace {
Digest proofSet(const Report &report) {
  // Include evidence keys (subject, question, implementation dependencies,
  // verifier environment) and result identities without serializing every
  // test observation into the release plan. Ordering and cache hits have
  // no effect on the digest.
  std::vector<Digest> claims;
  for (const auto &record : report.evidence) {
    if (!record.reusable)
      throw Error("release_policy", "evidence is not reusable", record.obligation.str());
    claims.push_back(
        hash("release-obligation/1",
             encode(Array{record.obligation.str(), record.subject.str(), name(record.kind),
                          name(record.status), record.key.hex(), record.output.hex()})));
  }
  for (const auto &analysis : report.analyses)
    claims.push_back(hash("release-analysis/1", encode(analysis)));
  for (const auto &artifact : report.artifacts)
    claims.push_back(hash("release-reproduction/1", encode(artifact)));
  for (const auto &budget : report.budgets)
    if (budget.at("mode") == "required")
      claims.push_back(hash("release-budget/1", budget.at("key").string()));
  std::sort(claims.begin(), claims.end());
  std::string bytes;
  for (const auto &digest : claims)
    bytes.append(reinterpret_cast<const char *>(digest.bytes.data()), digest.bytes.size());
  return hash("release-evidence/1", bytes);
}
} // namespace

Digest Plan::review() const { return hash(Format, encode(manifest)); }

Object Plan::describe(const Engine &engine, bool verbose) const {
  auto result = manifest.object();
  result["ok"] = true;
  result["review"] = review().hex();
  result["stats"] = statistics(engine, verbose);
  return result;
}

Plan plan(Engine &engine, const SessionOptions &options, NodeID entry) {
  if (!options.target.isNative() || options.grants)
    throw Error("release", "select the native target without capability grants");
  auto &graph = engine.view();
  auto signature = readSignature(graph, entry);
  if (!signature.capabilities.empty())
    throw Error("release", "deployment requires an entry without external providers",
                entry.str());
  auto report = verify(engine, options.policy, options.jobs);
  if (!report.ok()) {
    std::string message = "operator policy was not satisfied";
    if (!report.diagnostics.empty()) {
      auto &diagnostic = report.diagnostics.front();
      if (auto *detail = diagnostic.find("message"))
        message += ": " + detail->string();
    }
    throw Error("release_policy", message, entry.str());
  }
  auto selected = library::checkResolutions(engine, options.policy, entry, false,
                                            options.runner.memoryBytes);
  auto approved = report.reviewedObjects();
  auto units = compileUnits(engine, entry, options.jobs, UnitOutput::DigestOnly);
  Runner::ObjectPins pins;
  for (auto &unit : units) {
    approved.check(unit.id, unit.digest);
    pins.emplace(unit.id, unit.digest);
  }
  auto artifact = api::workspace_graph::objectSet(graph, options.target, units);
  auto manifest = Object{
      {"format", Format},
      {"snapshot", graph.digest().hex()},
      {"archive", archiveDigest(graph).hex()},
      {"entry", entry.str()},
      {"interface", hash("release-interface/1", encode(signature.description())).hex()},
      {"effects", signature.effects.value()},
      {"target", options.target.identity()},
      {"runner", options.runner.identity()},
      {"semantics", SemanticsVersion},
      {"policy", hash("release-policy/1", encode(options.policy.value())).hex()},
      {"evidence", proofSet(report).hex()},
      {"checked", report.checked},
      {"obligations", report.evidence.size() + report.analyses.size() +
                          report.artifacts.size() + report.budgets.size()},
      {"analyses", report.analyses.size()},
      {"resolutions", hash("release-resolutions/1", encode(selected)).hex()},
      {"artifact", artifact.hex()},
      {"units", units.size()}};
  return {std::move(manifest), std::move(pins)};
}
} // namespace graphc::release
