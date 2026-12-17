#include "Assertions.h"
#include "../Semantics/Body.h"
#include "../Semantics/Functions.h"
#include "graphc/Verification/Verification.h"

namespace graphc {
namespace {
// Preserve each checked predicate and its syntactic control context. There
// is no attempt to decide semantic equivalence of rewritten predicates here.
void collect(const Value &expr, Array &path, std::set<Digest> &guards) {
  const auto *args = std::get_if<Array>(&expr.data);
  if (!args || args->empty())
    return;
  if (path.size() > MaxExpressionDepth)
    throw Error("limit", "expression nesting exceeds 48");
  const auto &op = args->front().string();
  if (op == "literal")
    return;
  if (op == "record" && args->size() == 2) {
    for (const auto &[field, element] : args->at(1).object()) {
      path.emplace_back(Array{"record", field});
      collect(element, path, guards);
      path.pop_back();
    }
    return;
  }
  if (op == "assert" && args->size() == 3)
    guards.insert(hash("assertion", encode(Array{path, (*args)[1]})));
  for (size_t i = 1; i < args->size(); ++i) {
    if (((op == "if" && args->size() == 4) || (op == "assert" && args->size() == 3)) &&
        i >= 2)
      path.emplace_back(Array{op, i, hash("predicate", encode((*args)[1])).hex()});
    else if (op == "let" && i == 2)
      path.emplace_back(Array{op, i, hash("initializer", encode((*args)[1])).hex()});
    else if (op == "fold" && i == 4)
      // The next check may observe the entire previous step. Protect its
      // recurrence and its reachability as well as the guard itself.
      path.emplace_back(Array{op, i, hash("recurrence", encode(expr)).hex()});
    else
      path.emplace_back(i);
    collect((*args)[i], path, guards);
    path.pop_back();
  }
}
// A guard may read through a shared view or observe the current allocation
// budget. Preserve earlier operands which may have changed that state. Only
// the condition is common to the alternatives of a lazy branch.
void collectMemory(const Value &expr, Array &path, std::set<Digest> &guards) {
  const auto *args = std::get_if<Array>(&expr.data);
  if (!args || args->empty())
    return;
  if (path.size() > MaxExpressionDepth)
    throw Error("limit", "expression nesting exceeds 48");
  const auto &op = args->front().string();
  if (op == "assert" && args->size() == 3)
    guards.insert(hash("assertion", encode(Array{path, (*args)[1]})));
  std::string prefix;
  detail::eachOperand(expr, [&](const Value &child, size_t index, std::string_view field) {
    bool step = (op == "fold" && index == 4) || (op == "each" && index == 3);
    path.emplace_back(
        Array{op, index, field, step ? hash("recurrence", encode(expr)).hex() : prefix});
    collectMemory(child, path, guards);
    path.pop_back();
    if (index == 1 || (op != "if" && op != "try_alloc"))
      prefix = hash("memory-prefix", encode(Array{prefix, child})).hex();
  });
}

std::set<Digest> assertions(const Value &body, bool memory) {
  Array path;
  std::set<Digest> guards;
  if (memory)
    collectMemory(body, path, guards);
  else
    collect(body, path, guards);
  return guards;
}
// Every call in a protected expression can change its outcome. Use the
// source operand walker so labels and literal data never contribute calls.
struct ControlReads {
  std::set<NodeID> &roots;
  std::vector<NodeID> calls;
  bool memory;

  bool collect(const Value &expr, size_t depth = 0) {
    auto *args = std::get_if<Array>(&expr.data);
    if (!args || args->empty())
      return false;
    if (depth > MaxExpressionDepth)
      throw Error("limit", "expression nesting exceeds 48");
    auto &op = args->front().string();
    auto begin = calls.size();
    if (op == "call" && args->size() >= 2)
      calls.push_back(NodeID::parse(args->at(1).string()));
    if (memory && op == "assert")
      roots.insert(calls.begin(), calls.end());

    bool guard = op == "assert", guardedBranch = false, guardedStep = false;
    auto first = begin;
    detail::eachOperand(expr, [&](const Value &child, size_t index, std::string_view) {
      bool nested = collect(child, depth + 1);
      if (index == 1)
        first = calls.size();
      guard |= nested;
      guardedBranch |= nested && (index == 2 || index == 3);
      guardedStep |= nested && ((op == "fold" && index == 4) || (op == "each" && index == 3));
    });
    if (op == "assert" ||
        (guardedBranch && (op == "if" || op == "let" || op == "try_alloc" || op == "mut")))
      roots.insert(calls.begin() + begin, calls.begin() + first);
    if (guardedStep)
      roots.insert(calls.begin() + begin, calls.end());
    return guard;
  }
};
} // namespace

std::set<NodeID> detail::assertionEdits(const Snapshot &base, const Snapshot &candidate,
                                        std::span<const NodeID> changed, Store *cache) {
  std::set<NodeID> edits;
  for (auto id : changed) {
    const auto *old = base.find(id);
    if (!old || old->kind != NodeKind::Function)
      continue;
    const auto *now = candidate.find(id);
    if (!now || old->revision != now->revision)
      edits.insert(id);
  }
  if (edits.empty())
    return {};

  auto subjects = cache ? CheckPlan::guardSubjects(*cache, base) : std::nullopt;
  std::set<NodeID> roots;
  auto scan = [&](NodeID id) {
    const auto &node = base.at(id);
    if (!node.dependencies.empty())
      ControlReads{roots, {}, Effects::parse(node.payload.at("effects")).memory}.collect(
          node.payload.at("body"));
  };
  std::set<NodeID> reached;
  if (subjects) {
    // Successful validation already enumerated every possible guard
    // subject for this exact input set. Only inspect those bodies.
    for (auto id : *subjects)
      scan(id);
  } else {
    // Without a summary, visit each possible caller of an edited body
    // once. Even an entry called with the full depth budget can execute
    // at most MaxCallDepth - 1 nested calls. Shortening a path requires
    // editing a closer caller.
    reached = edits;
    std::vector<NodeID> callers(edits.begin(), edits.end());
    size_t next = 0;
    for (int64_t depth = 1; depth < MaxCallDepth && next < callers.size(); ++depth) {
      auto level = callers.size();
      for (; next < level; ++next)
        for (auto edge : base.incoming(callers[next]))
          if (edge.kind == DependencyKind::Implementation &&
              base.at(edge.target).kind == NodeKind::Function &&
              reached.insert(edge.target).second)
            callers.push_back(edge.target);
    }
    for (auto id : callers)
      scan(id);
  }

  // Walk only from calls inside protected expressions. The indexed path
  // records visited callees. The reverse search already has a set of
  // possible contributors, so consume that set as they are visited.
  std::vector<NodeID> inputs;
  auto visit = [&](NodeID id) {
    if (subjects ? reached.insert(id).second : reached.erase(id) != 0)
      inputs.push_back(id);
  };
  for (auto id : roots)
    visit(id);
  std::set<NodeID> result;
  size_t next = 0;
  for (int64_t depth = 1; depth < MaxCallDepth && next < inputs.size(); ++depth) {
    auto level = inputs.size();
    for (; next < level; ++next) {
      auto id = inputs[next];
      if (edits.contains(id))
        result.insert(id);
      for (auto edge : base.at(id).dependencies)
        if (edge.kind == DependencyKind::Implementation)
          visit(edge.target);
    }
  }
  return result;
}

AssertionChanges assertionChanges(const Value &oldBody, const Value &newBody, bool memory) {
  auto old = assertions(oldBody, memory), now = assertions(newBody, memory);
  AssertionChanges delta;
  for (auto id : old)
    delta.removed += !now.contains(id);
  for (auto id : now)
    delta.added += !old.contains(id);
  return delta;
}
} // namespace graphc
