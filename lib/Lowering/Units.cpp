#include "Catalog.h"
#include "graphc/Lowering/Compiler.h"
#include <algorithm>

namespace graphc {
namespace {
std::vector<NodeID> closure(const Snapshot &snapshot, NodeID root) {
  std::vector<NodeID> work{root};
  std::set<NodeID> units{root};
  for (size_t i = 0; i < work.size(); ++i) {
    auto unit = work[i];
    auto &node = snapshot.at(unit);
    if (node.kind != NodeKind::Function)
      throw Error("type", "expected a function", unit.str());
    for (auto edge : node.dependencies)
      if (edge.kind == DependencyKind::Implementation && units.insert(edge.target).second)
        work.push_back(edge.target);
  }
  return {units.begin(), units.end()};
}
} // namespace

std::vector<CompiledUnit> compileUnits(Engine &engine, std::optional<NodeID> root,
                                       unsigned jobs, UnitOutput output) {
  std::optional<detail::FunctionPlan> plan;
  std::vector<NodeID> selected;
  if (root)
    selected = closure(engine.view(), *root);
  else
    plan.emplace(engine, "objects");
  const auto &work = plan ? plan->work : selected;
  std::vector<QueryRequest> requests;
  requests.reserve(work.size());
  for (auto unit : work)
    requests.push_back({"compile", unit});
  auto outputs = engine.runMany(requests, jobs);
  std::vector<CompiledUnit> results;
  if (plan && plan->previous) {
    results = detail::restoreCatalog(*plan, output);
    engine.event("objects_carried", results.size());
  }
  size_t carried = results.size();
  results.reserve(carried + outputs.size());
  bool reusable = true;
  for (size_t i = 0; i < requests.size(); ++i) {
    auto &outcome = outputs[i];
    const auto &result = outcome.get();
    reusable &= result.reusable;
    auto size = result.bytes.size();
    results.push_back(
        {requests[i].id, result.output,
         output == UnitOutput::Object ? std::move(outcome.result.bytes) : std::string{},
         size});
  }
  if (plan) {
    if (carried && !outputs.empty())
      std::inplace_merge(results.begin(), results.begin() + carried, results.end(),
                         [](const auto &a, const auto &b) { return a.id < b.id; });
    if (plan->previous) {
      auto ids = engine.view().select({NodeKind::Function});
      if (!std::equal(ids.begin(), ids.end(), results.begin(), results.end(),
                      [](auto id, const auto &unit) { return id == unit.id; }))
        throw Error("corrupt", "object catalog differs from selected functions");
    }
    if (reusable)
      detail::publishCatalog(*plan, results);
  }
  return results;
}
} // namespace graphc
