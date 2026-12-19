#include "Functions.h"
#include "Body.h"
#include "TypeReferences.h"
#include "graphc/Semantics/Function.h"
#include <algorithm>
#include <cstring>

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
    if (reuseParent(snapshot, name == "objects"))
      return;
  }
  work = snapshot.select({NodeKind::Function});
  count = work.size();
  // On a whole-graph cold path materialize once before parallel checking.
  if (count >= MinimumSize && count >= snapshot.size() / 2)
    (void)snapshot.nodes();
}

bool FunctionPlan::reuseParent(const Snapshot &snapshot, bool inlineBodies) {
  auto base = index.predecessor();
  if (!base || base->size() < MinimumSize)
    return false;
  auto old = inputs(*base);
  previous = index.get(old.digest);
  if (!previous)
    return false;

  auto changes =
      functionChanges(snapshot, *base, snapshot.changesFrom(*base), false, inlineBodies);
  work.assign(changes.work.begin(), changes.work.end());
  removed = std::move(changes.removed);
  if (work.size() > count)
    throw Error("corrupt", "invalid function change set");
  return true;
}

FunctionChanges functionChanges(const Snapshot &snapshot, const Snapshot &base,
                                std::span<const NodeID> changed, bool explain,
                                bool inlineBodies) {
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
  if (inlineBodies) {
    // All materialized copies include the wrapper's body and its constant,
    // type and nested-wrapper dependencies. An unmarked caller is the end
    // of this propagation. Removing the marker also changes old copies.
    std::vector<NodeID> work(result.work.begin(), result.work.end());
    for (size_t i = 0; i < work.size(); ++i) {
      auto id = work[i];
      auto *prior = base.find(id);
      if (!snapshot.at(id).payload.find("inline") &&
          !(isFunction(prior) && prior->payload.find("inline")))
        continue;
      for (auto edge : snapshot.incoming(id)) {
        if (edge.kind != DependencyKind::Implementation ||
            !isFunction(snapshot.find(edge.target)))
          continue;
        if (result.work.insert(edge.target).second)
          work.push_back(edge.target);
        if (explain)
          result.callers.insert(edge.target);
      }
    }
  }
  return result;
}

void FunctionPlan::publish(std::string_view data, std::span<const std::string> blobs) const {
  if (needsPublication())
    index.publish(*key, data, blobs);
}

namespace {
constexpr std::string_view CheckHeader = "GCT1";

bool containsAssertion(const Value &expr) {
  auto *args = std::get_if<Array>(&expr.data);
  if (!args || args->empty())
    return false;
  if (args->front().string() == "assert")
    return true;
  bool found = false;
  eachOperand(expr, [&](const Value &child, size_t, std::string_view) {
    if (!found)
      found = containsAssertion(child);
  });
  return found;
}

std::set<NodeID> decodeSubjects(std::string_view data) {
  if (!data.starts_with(CheckHeader))
    throw Error("corrupt", "invalid type check summary");
  data.remove_prefix(CheckHeader.size());
  NodeID id;
  if (data.size() % id.bytes.size())
    throw Error("corrupt", "truncated assertion subject list");
  std::set<NodeID> ids;
  while (!data.empty()) {
    std::memcpy(id.bytes.data(), data.data(), id.bytes.size());
    data.remove_prefix(id.bytes.size());
    if (!ids.empty() && id <= *ids.rbegin())
      throw Error("corrupt", "unordered assertion subject list");
    ids.insert(ids.end(), id);
  }
  return ids;
}
} // namespace

CheckPlan::CheckPlan(Engine &engine) : FunctionPlan(engine, "types") {
  if (previous)
    subjects = decodeSubjects(*previous);
}

void CheckPlan::publishCoverage(const Snapshot &snapshot) {
  if (!needsPublication())
    return;
  for (auto id : removed)
    subjects.erase(id);
  // Successful checkFunction queries have established exact call edges
  // and bounded expression depth. Keep a conservative candidate set.
  for (auto id : work) {
    const auto &node = snapshot.at(id);
    auto calls = [](Dependency edge) { return edge.kind == DependencyKind::Implementation; };
    if (std::any_of(node.dependencies.begin(), node.dependencies.end(), calls) &&
        containsAssertion(node.payload.at("body")))
      subjects.insert(id);
    else
      subjects.erase(id);
  }
  std::string data(CheckHeader);
  for (auto id : subjects)
    data.append(reinterpret_cast<const char *>(id.bytes.data()), id.bytes.size());
  publish(data);
}

std::optional<std::set<NodeID>> CheckPlan::guardSubjects(Store &store,
                                                         const Snapshot &snapshot) {
  if (snapshot.size() < MinimumSize)
    return {};
  Engine reader(store, snapshot);
  registerSemantics(reader);
  ResultIndex index(reader, "types");
  if (auto data = index.get(inputs(snapshot).digest))
    return decodeSubjects(*data);
  return {};
}
} // namespace graphc::detail
