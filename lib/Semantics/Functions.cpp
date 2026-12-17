#include "Functions.h"
#include "TypeReferences.h"
#include "graphc/Semantics/Function.h"

namespace graphc::detail {
namespace {
constexpr size_t MinimumSize = 1024;

NodeSet inputs(const Snapshot &snapshot) {
  auto functions = snapshot.group(NodeKind::Function);
  auto constants = snapshot.group(NodeKind::Constant);
  auto types = snapshot.group(NodeKind::Type);
  return {hash("function-inputs", encode(Array{2, functions.digest.hex(),
                                               constants.digest.hex(), types.digest.hex()})),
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

std::vector<NodeID> typedConstants(Engine &engine) {
  auto &snapshot = engine.view();
  auto group = snapshot.group(NodeKind::Constant);
  if (!group.count)
    return {};
  auto ids = snapshot.select({NodeKind::Constant});
  // Classification depends only on the exact ordered (id, revision) set.
  // Never use this local index as evidence that any value is well typed.
  ResultIndex index(engine, "constant-kinds", ResultIndex::Purpose::Enumeration);
  auto input = group.digest;
  auto stored = index.get(input);
  if (!stored) {
    std::string kinds;
    kinds.reserve(ids.size());
    for (auto id : ids)
      kinds.push_back(Constant::accepts(snapshot.at(id)) ? '1' : '0');
    index.publish(input, kinds, {});
    stored.emplace(std::move(kinds));
  }
  if (stored->size() != ids.size() || stored->find_first_not_of("01") != std::string::npos)
    throw Error("corrupt", "invalid constant classification");
  size_t count = 0;
  for (size_t i = 0; i < ids.size(); ++i)
    if ((*stored)[i] == '1')
      ids[count++] = ids[i];
  ids.resize(count);
  return ids;
}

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
  std::set<NodeID> interfaces;
  std::set<Dependency> visited;
  std::vector<Dependency> dependencies;
  auto visit = [&](NodeID id, DependencyKind kind) {
    if (visited.insert({id, kind}).second)
      dependencies.push_back({id, kind});
  };
  for (auto id : changed) {
    auto *before = base.find(id), *now = snapshot.find(id);
    if (before && now && before->revision == now->revision)
      continue;
    if (isFunction(now))
      result.work.insert(id);
    else if (isFunction(before))
      result.removed.push_back(id);

    // Prior successful checks prove unchanged references resolved to
    // the right kind. New references are in changed functions. Snapshot
    // construction rules out missing targets.
    if (!before || !now)
      continue;
    if (isFunction(before) && (!isFunction(now) || visibleChange(*before, *now)))
      interfaces.insert(id);
    if (before->kind == NodeKind::Type)
      visit(id, DependencyKind::Layout);
    if (before->kind == NodeKind::Constant)
      visit(id, DependencyKind::Resource);
  }

  // Follow by-value declarations back to the immediate layout or constant
  // a function reads. The visited set also bounds malformed cyclic drafts.
  for (size_t i = 0; i < dependencies.size(); ++i) {
    auto [id, kind] = dependencies[i];
    bool layout = kind == DependencyKind::Layout;
    for (auto edge : snapshot.incoming(id)) {
      if (edge.kind != kind)
        continue;
      auto *reader = snapshot.find(edge.target);
      if (layout && reader && reader->kind == NodeKind::Type)
        visit(reader->id, DependencyKind::Layout);
      if (layout && reader && reader->kind == NodeKind::Constant)
        visit(reader->id, DependencyKind::Resource);
      if (!isFunction(reader))
        continue;
      result.work.insert(reader->id);
      if (explain)
        (layout ? result.layouts : result.readers).insert(reader->id);
      // A reference in an interface changes the resolved ABI without
      // changing the function's local revision. Body-only uses stop here.
      if (layout)
        eachSignatureReference(reader->payload, [&](const Value &ref) {
          if (NodeID::parse(ref.string()) == id)
            interfaces.insert(reader->id);
        });
    }
  }
  for (auto target : interfaces) {
    for (auto edge : snapshot.incoming(target)) {
      if (edge.kind != DependencyKind::Implementation ||
          !isFunction(snapshot.find(edge.target)))
        continue;
      result.work.insert(edge.target);
      if (explain)
        result.callers.insert(edge.target);
    }
  }
  return result;
}

void FunctionPlan::publish(std::string_view data, std::span<const std::string> blobs) const {
  if (needsPublication())
    index.publish(*key, data, blobs);
}

} // namespace graphc::detail
