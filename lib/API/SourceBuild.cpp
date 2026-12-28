#include "SourceBuild.h"
#include "Internal.h"
#include "Standard.h"
#include "graphc/Semantics/Tasks.h"

namespace graphc::api::workspace_graph {
using namespace packages;
Object verifyGraph(Store &store, Snapshot graph, const SessionOptions &options,
                   const EvidencePolicy &policy, Counts &counts) {
  Engine engine(store, std::move(graph), options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report = verify(engine, policy, options.jobs);
  auto summary = report.value(engine);
  counts.add(summary);
  if (!report.ok()) {
    auto result = summary.object();
    boundReport(result, Object{});
    return result;
  }
  return Object{{"ok", true},
                {"snapshot", summary.at("snapshot")},
                {"checked", summary.at("checked")},
                {"obligations", summary.at("obligations")},
                {"stats", summary.at("stats")}};
}

Array delta(const Lockfile *previous, const Lockfile &lock, bool scoped) {
  std::set<std::string> names;
  // A scoped check builds a subset. It cannot infer removals from the
  // workspace, including packages required by other consumers.
  if (previous && !scoped)
    for (auto &[name, item] : previous->packages)
      names.insert(name);
  for (auto &[name, item] : lock.packages)
    names.insert(name);
  auto describe = [](const Release *r) -> Value {
    if (!r)
      return {};
    return Object{{"version", r->manifest.version.str()}, {"digest", r->digest.hex()}};
  };
  Array changes;
  for (auto &name : names) {
    auto *old = previous && previous->packages.contains(name) ? &previous->packages.at(name)
                                                              : nullptr;
    auto *next = lock.packages.contains(name) ? &lock.packages.at(name) : nullptr;
    if (old && next && old->digest == next->digest)
      continue;
    auto boundary = [](const Release *r) -> Value {
      if (!r)
        return {};
      auto &m = r->manifest;
      if (!m.nativeDependency.empty())
        return m.nativeDependency;
      return r->manifest.native.isNull() ? r->manifest.transport : r->manifest.native;
    };
    changes.emplace_back(Object{{"name", name},
                                {"from", describe(old)},
                                {"to", describe(next)},
                                {"trust_changed", boundary(old) != boundary(next)}});
  }
  return changes;
}

Object trust(const Lockfile &solution) {
  Object result;
  for (const auto &[name, item] : solution.packages) {
    auto &m = item.manifest;
    if (!m.nativeDependency.empty()) {
      result[name] = Object{{"native_dependency", m.nativeDependency}};
      continue;
    }
    auto &contract = m.native.isNull() ? m.transport : m.native;
    if (contract.isNull())
      continue;
    Object summary{{"abi", contract.at("abi")},
                   {"library", contract.at("library")},
                   {"version", contract.at("version")},
                   {"targets", contract.at("targets")},
                   {"assumptions", contract.at("assumptions")}};
    if (auto *options = contract.find("options"))
      summary["options"] = *options;
    if (auto *ops = contract.find("operations"))
      summary["operations"] = ops->object().size();
    else
      summary["capability"] = contract.at("capability");
    result[name] = std::move(summary);
  }
  return result;
}

Object addBundled(Store &cache, const SessionOptions &options, const Manifest &imports,
                  Counts &counts, std::map<Digest, Artifact> &artifacts) {
  std::vector<Artifact> standardItems;
  auto result = standard::build(cache, options, standardItems, &imports);
  if (!result.at("ok").boolean())
    return result.object();
  for (const auto &row : result.at("releases").array()) {
    if (auto *deps = row.find("dependencies"))
      counts.add(*deps);
    counts.add(row.at("verification"));
  }
  for (auto &item : standardItems)
    artifacts.emplace(item.release.digest, std::move(item));
  return Object{{"ok", true}};
}
Digest nativeExportPins(const Snapshot &snapshot, const SessionOptions &options,
                        const Report *report) {
  Array evidence, analyses;
  if (report) {
    for (const auto &record : report->evidence)
      evidence.emplace_back(Array{record.obligation.str(), name(record.status),
                                  record.key.hex(), record.output.hex()});
    for (const auto &record : report->analyses)
      analyses.emplace_back(
          Array{record.at("rule"), record.at("key"), record.at("evidence")});
  }
  return hash(
      "native-export-pins/1",
      encode(Array{snapshot.digest().hex(), options.target.identity(), options.policy.value(),
                   report ? Value(report->required.value()) : Value{},
                   options.runner.identity(), options.solver.timeoutMs,
                   options.solver.resourceLimit, options.mutationTesting, std::move(evidence),
                   std::move(analyses)}));
}

Digest objectSet(const Snapshot &snapshot, const Target &target,
                 const std::vector<CompiledUnit> &units) {
  auto contents = encode(Array{1, target.identity()});
  Array plans;
  for (const auto &unit : units) {
    contents.append(reinterpret_cast<const char *>(unit.id.bytes.data()),
                    unit.id.bytes.size());
    contents.append(reinterpret_cast<const char *>(unit.digest.bytes.data()),
                    unit.digest.bytes.size());
    if (auto schedule = taskSchedule(snapshot, unit.id); !schedule.isNull())
      plans.emplace_back(Array{unit.id.str(), std::move(schedule)});
  }
  // The host schedule can change independently of its compiled frame thunks.
  auto digest = hash("object-set", contents);
  return plans.empty()
             ? digest
             : hash("task-artifact/1", encode(Array{digest.hex(), std::move(plans)}));
}

} // namespace graphc::api::workspace_graph
