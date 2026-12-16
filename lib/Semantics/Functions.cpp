#include "Functions.h"

namespace graphc::detail {
namespace {
constexpr size_t MinimumSize = 1024;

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
    auto functions = snapshot.group(NodeKind::Function);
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
  auto old = base->group(NodeKind::Function);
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
                                std::span<const NodeID> changed) {
  FunctionChanges result;
  for (auto id : changed) {
    auto *before = base.find(id), *now = snapshot.find(id);
    if (!isFunction(now)) {
      if (isFunction(before))
        result.removed.push_back(id);
      // A dangling edge is rejected by snapshot construction. An unchanged
      // caller with a non-function target must still fail its type check.
      if (!now || !isFunction(before))
        continue;
    } else {
      if (before && now->revision == before->revision)
        continue;
      result.work.insert(id);
      if (!isFunction(before) || !visibleChange(*before, *now))
        continue;
    }
    for (auto edge : snapshot.incoming(id))
      if (edge.kind == DependencyKind::Implementation &&
          snapshot.at(edge.target).kind == NodeKind::Function)
        result.work.insert(edge.target);
  }
  return result;
}

void FunctionPlan::publish(std::string_view data, std::span<const std::string> blobs) const {
  if (needsPublication())
    index.publish(*key, data, blobs);
}

} // namespace graphc::detail
