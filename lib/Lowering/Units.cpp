#include "graphc/Lowering/Compiler.h"

namespace graphc {
std::vector<CompiledUnit> compileUnits(Engine &engine, std::optional<NodeID> root,
                                       unsigned jobs) {
  std::set<NodeID> units;
  if (root) {
    std::vector<NodeID> work{*root};
    units.insert(*root);
    for (size_t i = 0; i < work.size(); ++i) {
      auto unit = work[i];
      auto &node = engine.view().at(unit);
      if (node.kind != NodeKind::Function)
        throw Error("type", "expected a function", unit.str());
      for (auto edge : node.dependencies)
        if (edge.kind == DependencyKind::Implementation && units.insert(edge.target).second)
          work.push_back(edge.target);
    }
  } else {
    for (auto &[id, node] : engine.view().nodes())
      if (node->kind == NodeKind::Function)
        units.insert(id);
  }
  std::vector<QueryRequest> requests;
  requests.reserve(units.size());
  for (auto unit : units)
    requests.push_back({"compile", unit});
  auto outputs = engine.runMany(requests, jobs);
  std::vector<CompiledUnit> results;
  results.reserve(outputs.size());
  for (size_t i = 0; i < requests.size(); ++i) {
    auto &outcome = outputs[i];
    auto digest = outcome.get().output;
    results.push_back({requests[i].id, digest, std::move(outcome.result.bytes)});
  }
  return results;
}
} // namespace graphc
