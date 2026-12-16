#include "Functions.h"

namespace graphc::detail {
namespace {
constexpr size_t MinimumSize = 1024;

NodeSet inputs(const Snapshot &snapshot) {
  auto functions = snapshot.group(NodeKind::Function);
  auto constants = snapshot.group(NodeKind::Constant);
  return {hash("function-inputs",
               encode(Array{1, functions.digest.hex(), constants.digest.hex()})),
          functions.count};
}

bool isFunction(const Node *node) { return node && node->kind == NodeKind::Function; }

bool visibleChange(const Node &a, const Node &b) {
  for (auto facet : {DependencyKind::ABI, DependencyKind::Effect})
    if (a.fingerprint(facet) != b.fingerprint(facet))
      return true;
  return false;
}
} // namespace

FunctionPlan::FunctionPlan(Engine &engine, std::string_view name) : index(engine, name) {
  const auto &snapshot = engine.view();
  if (index && snapshot.size() >= MinimumSize) {
    auto functions = inputs(snapshot);
    key = functions.digest;
    count = functions.count;
    previous = index.get(*key);
    if (previous) {
      exact = true;
      return;
    }
    if (reuseParent(snapshot))
      return;
  }
  work = snapshot.select({NodeKind::Function});
  count = work.size();
  // On a whole-graph cold path materialize once before parallel checking.
  if (count >= MinimumSize && count >= snapshot.size() / 2)
    (void)snapshot.nodes();
}

bool FunctionPlan::reuseParent(const Snapshot &snapshot) {
  auto base = index.predecessor();
  if (!base || base->size() < MinimumSize)
    return false;
  auto old = inputs(*base);
  previous = index.get(old.digest);
  if (!previous)
    return false;

  auto changes = functionChanges(snapshot, *base, snapshot.changesFrom(*base));
  work.assign(changes.work.begin(), changes.work.end());
  removed = std::move(changes.removed);
  if (work.size() > count)
    throw Error("corrupt", "invalid function change set");
  return true;
}

FunctionChanges functionChanges(const Snapshot &snapshot, const Snapshot &base,
                                std::span<const NodeID> changed, bool explain) {
  FunctionChanges result;
  for (auto id : changed) {
    auto *before = base.find(id), *now = snapshot.find(id);
    if (before && now && before->revision == now->revision)
      continue;
    if (isFunction(now))
      result.work.insert(id);
    else if (isFunction(before))
      result.removed.push_back(id);

    // Prior successful checks prove every unchanged call and constant read
    // resolved to the right kind. New references are in changed functions,
    // and snapshot construction rules out missing targets.
    if (!before || !now)
      continue;
    auto readers = before->kind == NodeKind::Constant;
    auto callers = isFunction(before) && (!isFunction(now) || visibleChange(*before, *now));
    if (!readers && !callers)
      continue;
    auto kind = readers ? DependencyKind::Resource : DependencyKind::Implementation;
    for (auto edge : snapshot.incoming(id)) {
      if (edge.kind != kind || !isFunction(snapshot.find(edge.target)))
        continue;
      result.work.insert(edge.target);
      if (explain)
        (readers ? result.readers : result.callers).insert(edge.target);
    }
  }
  return result;
}

void FunctionPlan::publish(std::string_view data, std::span<const std::string> blobs) const {
  if (needsPublication())
    index.publish(*key, data, blobs);
}

} // namespace graphc::detail
