#pragma once
#include "graphc/API/Session.h"
#include "graphc/Packages/Package.h"

namespace graphc::api::workspace_graph {
struct Counts {
  Object data;
  void add(const Value &verification) { accumulate(verification.at("stats")); }
  void accumulate(const Value &stats) {
    for (const auto &[name, count] : stats.object()) {
      auto [it, unused] = data.try_emplace(name, 0);
      it->second = it->second.unsignedInteger() + count.unsignedInteger();
    }
  }
};

Object verifyGraph(Store &, Snapshot, const SessionOptions &, const EvidencePolicy &,
                   Counts &);
Array delta(const packages::Lockfile *, const packages::Lockfile &, bool scoped);
Object trust(const packages::Lockfile &);
Object addBundled(Store &, const SessionOptions &, const packages::Manifest &, Counts &,
                  std::map<Digest, packages::Artifact> &);
Digest nativeExportPins(const Snapshot &, const SessionOptions &, const Report *);
Digest objectSet(const Snapshot &, const Target &, const std::vector<CompiledUnit> &);
} // namespace graphc::api::workspace_graph
