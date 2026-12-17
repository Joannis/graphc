#include "CallPaths.h"
#include "Internal.h"
#include "Traversal.h"
#include <algorithm>

namespace graphc::api {
// A free owner is still live at the call site. A read can be outlined by
// lending the storage. In particular, never turn an owner's capacity into
// a view's length. Check every occurrence before deduplicating captures.
bool needsViewCapture(const Expr &source, const Expr *parent, NodeID subject) {
  if (!source.type.owner() || (source.op != Op::Argument && source.op != Op::Local))
    return false;
  if (parent) {
    switch (parent->op) {
    case Op::Length:
    case Op::At:
    case Op::Slice:
    case Op::Borrow:
    case Op::Field:
    case Op::Utf8:
    case Op::Contains:
    case Op::Get:
    case Op::GetOr:
    case Op::Each:
    case Op::EmitBytes:
    case Op::Extend:
    case Op::TryExtend:
      return true;
    default:
      break;
    }
  }
  throw Error("ownership", "extract a read of the owner or the body of its mutable loan",
              subject.str());
}

namespace {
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
    sig.effects.memory |= expr.memoryOperation() || expr.type.collection();
    if (expr.op == Op::Argument) {
      needsViewCapture(expr, site.parent, fn.id);
      uses[{false, static_cast<size_t>(expr.number)}].push_back(&site.raw);
    } else if (expr.op == Op::Local) {
      // Only references outside the extracted tree become parameters.
      auto index = static_cast<size_t>(expr.number);
      if (index >= site.locals.size()) {
        needsViewCapture(expr, site.parent, fn.id);
        uses[{true, index - site.locals.size()}].push_back(&site.raw);
      }
    } else if (expr.op == Op::Call) {
      calls.insert(expr.target);
      sig.effects.input |= fn.callees.at(expr.target).effects.input;
      sig.effects.output |= fn.callees.at(expr.target).effects.output;
      sig.effects.memory |= fn.callees.at(expr.target).effects.memory;
      const auto &required = fn.callees.at(expr.target).capabilities;
      sig.capabilities.insert(required.begin(), required.end());
    } else if (expr.op == Op::External) {
      sig.capabilities.emplace(expr.capability, fn.sig.capabilities.at(expr.capability));
    } else if (expr.op == Op::Emit || expr.op == Op::EmitBytes) {
      sig.effects.output = true;
    } else if (expr.op == Op::Byte || expr.op == Op::InputLength ||
               expr.op == Op::InputView) {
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
    auto type =
        local ? root.locals.at(root.locals.size() - 1 - index) : fn.sig.parameters.at(index);
    Value arg = Array{local ? "local" : "arg", index};
    if (type.owner()) {
      arg = Array{"borrow", std::move(arg)};
      type = Type::view(type);
    }
    arguments.push_back(std::move(arg));
    sig.parameters.push_back(std::move(type));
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
