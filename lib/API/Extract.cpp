#include "Internal.h"
#include "Traversal.h"
#include <algorithm>

namespace graphc::api {
namespace {
// A call consumes a frame when reached. Include both branches in the bound.
// Bound every path that could traverse the new edge. Existing paths outside
// that slice are unaffected. A cycle in either direction prevents this bound.
class CallPaths {
public:
  CallPaths(const Snapshot &snapshot, bool reverse) : snapshot(snapshot), reverse(reverse) {}

  int64_t longest(NodeID node, int64_t live = 0) {
    auto [slot, fresh] = depths.emplace(node, 0);
    if (!fresh && !slot->second)
      throw Error("depth", "cannot bound a recursive path through the new call", node.str());
    if (live >= MaxCallDepth)
      throw Error("depth", "call path exceeds 256 frames", node.str());
    if (!fresh)
      return slot->second;
    const auto &edges = reverse ? snapshot.incoming(node) : snapshot.at(node).dependencies;
    int64_t length = 1;
    for (const auto &edge : edges)
      if (edge.kind == DependencyKind::Implementation &&
          snapshot.at(edge.target).kind == NodeKind::Function)
        length = std::max(length, 1 + longest(edge.target, live + 1));
    slot->second = length;
    return length;
  }

private:
  const Snapshot &snapshot;
  bool reverse;
  std::map<NodeID, int64_t> depths;
};

struct Capture {
  bool local;
  size_t index;
  auto operator<=>(const Capture &) const = default;
};

Extraction outline(const Snapshot &snapshot, const Function &fn,
                   const Site<const Value> &root, NodeID helper) {
  Value body = root.raw;
  Signature sig{{}, root.expr.type};
  std::map<Capture, std::vector<Value *>> uses;
  std::set<NodeID> calls;
  auto collect = [&](const Site<Value> &site) {
    const auto &expr = site.expr;
    if (expr.op == Op::Argument) {
      uses[{false, static_cast<size_t>(expr.number)}].push_back(&site.raw);
    } else if (expr.op == Op::Local) {
      // Only references outside the extracted tree become parameters.
      auto index = static_cast<size_t>(expr.number);
      if (index >= site.locals.size())
        uses[{true, index - site.locals.size()}].push_back(&site.raw);
    } else if (expr.op == Op::Call) {
      calls.insert(expr.target);
      sig.effects.input |= fn.callees.at(expr.target).effects.input;
      sig.effects.output |= fn.callees.at(expr.target).effects.output;
      const auto &required = fn.callees.at(expr.target).capabilities;
      sig.capabilities.insert(required.begin(), required.end());
    } else if (expr.op == Op::External) {
      sig.capabilities.emplace(expr.capability, fn.sig.capabilities.at(expr.capability));
    } else if (expr.op == Op::Emit) {
      sig.effects.output = true;
    } else if (expr.op == Op::Byte || expr.op == Op::InputLength) {
      sig.effects.input = true;
    }
  };
  std::vector<Type> bound;
  visit(body, root.expr, "", 0, bound, collect);
  Array arguments;
  for (const auto &[capture, sites] : uses) {
    auto [local, index] = capture;
    for (auto *site : sites)
      *site = Array{"arg", sig.parameters.size()};
    arguments.emplace_back(Array{local ? "local" : "arg", index});
    sig.parameters.push_back(local ? root.locals.at(root.locals.size() - 1 - index)
                                   : fn.sig.parameters.at(index));
  }
  if (sig.parameters.size() > MaxParameters || sig.inputWidth() > MaxSlots)
    throw Error("signature", "captures exceed 8 parameters or 64 scalar slots", fn.id.str());
  int64_t callers = CallPaths(snapshot, true).longest(fn.id);
  CallPaths below(snapshot, false);
  int64_t callees = 0;
  for (auto target : calls)
    callees = std::max(callees, below.longest(target));
  auto boundDepth = callers + 1 + callees;
  if (boundDepth > MaxCallDepth)
    throw Error("depth", "extra call could exceed the 256 frame depth limit", fn.id.str());

  // A new call changes the assumption set for every contract on the caller.
  // Leave specification decisions and the full verification gate intact.
  size_t contracts = 0;
  for (auto edge : snapshot.incoming(fn.id))
    if (snapshot.at(edge.target).kind == NodeKind::Contract &&
        edge.kind == DependencyKind::Implementation)
      ++contracts;
  Array call{"call", helper.str()};
  call.insert(call.end(), arguments.begin(), arguments.end());
  Object info = sig.description();
  info.emplace("arguments", std::move(arguments));
  info.emplace("depth_bound", boundDepth);
  info.emplace("contracts_to_review", contracts);
  auto payload = sig.description();
  payload.emplace("body", std::move(body));
  return {Object{{"id", helper.str()}, {"kind", "function"}, {"payload", std::move(payload)}},
          Array{Object{{"path", root.path}, {"body", std::move(call)}}}, std::move(info)};
}
} // namespace

Extraction planExtraction(Engine &engine, const Value &args) {
  auto subject = id(args);
  const auto &snapshot = engine.view();
  const auto &node = snapshot.at(subject);
  if (node.kind != NodeKind::Function)
    throw Error("type", "expected a function", subject.str());
  if (node.revision != Digest::parse(args.at("if_revision").string()))
    throw Error("conflict", "node revision changed", subject.str());
  auto helper = args.find("helper_id") ? id(args, "helper_id") : NodeID::random();
  if (snapshot.find(helper))
    throw Error("exists", "helper already exists", helper.str());
  auto path = expressionPath(node, args);
  auto fn = Function::deserialize(engine.run("type_check", subject).bytes);
  std::optional<Extraction> plan;
  auto select = [&](const Site<const Value> &site) {
    if (site.path == path)
      plan = outline(snapshot, fn, site, helper);
  };
  std::vector<Type> locals;
  visit(node.payload.at("body"), fn.body, "", 0, locals, select);
  if (!plan)
    throw Error("path", "path does not select an expression", subject.str());
  plan->create.emplace("name", args.at("name"));
  plan->info.emplace("analysis_stats", statistics(engine));
  return std::move(*plan);
}
} // namespace graphc::api
