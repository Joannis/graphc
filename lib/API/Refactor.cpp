#include "Refactor.h"
#include "CallPaths.h"
#include <algorithm>

namespace graphc::api::structural {
namespace {
// A source path is empty or starts with '/'. Mark syntax which has no
// predecessor explicitly, so the nil UUID remains a valid occurrence.
constexpr std::string_view Fresh = "+";

Value join(const Expression &source, const std::string &path, size_t depth, size_t &count,
           ExpressionIDs *inherited) {
  if (depth > MaxExpressionDepth || ++count > MaxExpressionOperations)
    throw Error("limit", "rewritten expression exceeds depth 48 or 4096 operations");
  if (inherited && source.path != Fresh)
    inherited->emplace(path, source.id);
  auto result = source.operation;
  size_t child = 0;
  detail::eachOperand(result, [&](Value &operand, size_t index, std::string_view key) {
    if (child >= source.operands.size())
      throw Error("encoding", "missing operand in refactoring");
    operand = join(source.operands[child++], detail::childPath(path, index, key), depth + 1,
                   count, inherited);
  });
  if (child != source.operands.size())
    throw Error("encoding", "extra operand in refactoring");
  return result;
}

Expression inlineBody(const Expression &source, size_t count, size_t depth = 0) {
  if (source.tag() == "arg") {
    auto index = source.operation.array()[1].unsignedInteger();
    return generated(Array{"local", depth + count - 1 - index});
  }
  auto copy = generated(source.operation);
  for (size_t i = 0; i < source.operands.size(); ++i)
    copy.operands.emplace_back(
        inlineBody(source.operands[i], count, depth + bindings(source, i)));
  return copy;
}

Object inlineCalls(Plan &plan, Engine &engine, const Value &step) {
  const auto &snapshot = engine.view();
  auto target = id(step, "target");
  requireFunction(snapshot, target);
  Tree callee(engine, target);
  Selector selector(snapshot, step);
  auto candidates = selector.candidates(snapshot, step);
  // Removing a frame must not turn a depth failure into success. Only paths
  // through selected callers can change. Recursion gives no finite bound.
  CallPaths callers(snapshot, true);
  int64_t below = CallPaths(snapshot, false).longest(target);
  size_t count = 0, changed = 0;
  for (auto subject : candidates) {
    Tree tree(engine, subject);
    size_t previous = count;
    Expansion expansion;
    auto visit = [&](auto &self, Expression &site) -> void {
      Captures captures;
      bool selected = selector.matches(tree, site, captures);
      for (auto &child : site.operands)
        self(self, child);
      if (!selected)
        return;
      if (count == previous && callers.longest(subject) + below > MaxCallDepth)
        throw Error("depth", "cannot preserve the call depth guard when inlining",
                    subject.str());
      expansion.charge(callee.body);
      auto inner = inlineBody(callee.body, site.operands.size());
      auto result = bindArguments(std::move(site.operands), std::move(inner));
      inherit(result, site);
      site = std::move(result);
      ++count;
    };
    visit(visit, tree.body);
    if (previous != count) {
      plan.put(rebuild(tree.node, tree.body, tree.node.payload.object()));
      ++changed;
    }
  }
  return {{"matches", count}, {"functions", changed}, {"target", target.str()}};
}

Object prune(Plan &plan, Engine &engine, const Value &step) {
  const auto &snapshot = engine.view();
  Reachability state(snapshot, plan.options.policy, step);
  auto ids = references(step, "ids");
  if (ids.empty() && !state.hasRoots)
    throw Error("roots", "prune requires exports, explicit roots or an explicit list of ids");
  if (ids.empty())
    ids = std::move(state.unused);
  else
    for (auto subject : ids) {
      (void)snapshot.at(subject);
      if (!state.unused.contains(subject))
        throw Error("referenced", "cannot remove a live or protected declaration",
                    subject.str());
      for (auto edge : snapshot.incoming(subject))
        if (!ids.contains(edge.target))
          throw Error("referenced", "retained node references this declaration",
                      subject.str());
    }
  for (auto subject : ids)
    plan.erase(subject);
  return {{"matches", ids.size()}, {"removed", ids.size()}};
}
} // namespace

void Plan::require(std::string_view action) const {
  if (!options.tools.includes(action))
    throw Error("operation", std::string(action) + " unavailable in this session");
}

void Plan::put(const Node &node) {
  auto *old = draft.find(node.id);
  require(old ? "graph.mutate" : "graph.create");
  touched.insert(node.id);
  if (same(&node, old))
    return;
  bytes += node.encodedBytes();
  if (bytes > 64 * 1024 * 1024)
    throw Error("limit", "refactoring exceeds 64 MiB of changed bindings");
  draft.putExact(node);
}

void Plan::erase(NodeID subject) {
  require("graph.remove");
  draft.erase(subject);
  touched.insert(subject);
}

Object Plan::run(Engine &engine, const Value &step) {
  validateStep(step);
  const auto &action = step.at("action").string();
  if (auto *pin = step.find("if_revision")) {
    auto subject = id(step, action == "inline" ? "target" : "id");
    if (engine.view().at(subject).revision != Digest::parse(pin->string()))
      throw Error("conflict", "node revision changed", subject.str());
  }
  Object info;
  if (action == "prune") {
    require("graph.remove");
    info = prune(*this, engine, step);
  } else {
    require("graph.mutate");
    if (action == "inline")
      info = inlineCalls(*this, engine, step);
    else if (action == "signature")
      info = changeSignature(*this, engine, step);
    else {
      if (action == "extract")
        require("graph.create");
      info = transform(*this, engine, step, action == "extract");
    }
  }
  auto matches = info.at("matches").unsignedInteger();
  if (auto *expected = step.find("expect");
      expected && expected->unsignedInteger() != matches)
    throw Error("conflict", action + " matched " + std::to_string(matches) + " instead of " +
                                std::to_string(expected->unsignedInteger()));
  if (!matches)
    throw Error("no_match", action + " found no matches");
  info["action"] = action;
  info["analysis_stats"] = statistics(engine);
  return info;
}

void Expansion::charge(const Value &operation) {
  if (++operations > MaxExpressionOperations ||
      (bytes += encode(operation).size()) > 16 * 1024 * 1024)
    throw Error("limit", "expanded expression exceeds function limits");
}
void Expansion::charge(const Expression &source) {
  charge(source.operation);
  for (const auto &operand : source.operands)
    charge(operand);
}

Expression generated(Value operation, std::vector<Expression> operands) {
  return {{}, std::string(Fresh), std::move(operation), std::move(operands)};
}

void inherit(Expression &site, const Expression &from) {
  site.id = from.id;
  site.path = from.path;
}

Value assemble(const Expression &body) {
  size_t count = 0;
  return join(body, "", 0, count, nullptr);
}

Node rebuild(const Node &old, const Expression &body, Object payload) try {
  ExpressionIDs ids;
  size_t count = 0;
  payload["body"] = join(body, "", 0, count, &ids);
  auto after = functionNode(old.id, std::move(payload), old.metadata);
  // An explicitly moved operand wins over the positional alignment heuristic.
  // Reserve all inherited IDs before assigning new or duplicated occurrences.
  std::set<NodeID> used;
  for (auto &[path, uuid] : ids)
    if (!used.insert(uuid).second)
      throw Error("encoding", "duplicate inherited expression identity");
  if (count > ids.size()) {
    auto aligned = expressionIDs(trackExpressions(old, after));
    std::string seed;
    for (auto &[path, uuid] : aligned) {
      if (ids.contains(path))
        continue;
      if (!used.insert(uuid).second) {
        if (seed.empty())
          seed = hash("refactor-expression",
                      encode(Array{1, old.id.str(), old.revision.hex(), after.revision.hex(),
                                   old.bindingData()}))
                     .hex();
        uuid = NodeID::named(encode(Array{"graphc.refactor-expression/1", seed, path}));
        if (!used.insert(uuid).second)
          throw Error("encoding", "expression identity collision");
      }
      ids.emplace(path, uuid);
    }
  }
  return withExpressionIDs(after, ids);
} catch (const Error &error) {
  throw error.atNode(old.id.str());
}

void rebase(Expression &source, size_t from, size_t to, size_t depth) {
  if (depth > MaxExpressionDepth)
    throw Error("limit", "rewritten expression exceeds depth 48");
  if (source.tag() == "local") {
    auto &index = std::get<Array>(source.operation.data).at(1);
    auto slot = index.unsignedInteger();
    if (slot >= depth) {
      if (slot - depth < from)
        throw Error("scope", "a captured local would escape its binding");
      index = slot - from + to;
    }
  }
  for (size_t i = 0; i < source.operands.size(); ++i)
    rebase(source.operands[i], from, to, depth + bindings(source, i));
}

Expression bindArguments(std::vector<Expression> args, Expression body) {
  // The ith argument is evaluated under i new lets. Bind even arguments
  // omitted from the new body: they may emit bytes, fail or invoke providers.
  for (auto i = args.size(); i > 0; --i) {
    auto &argument = args[i - 1];
    rebase(argument, 0, i - 1);
    auto outer = generated(Array{"let", Value{}, Value{}});
    outer.operands.push_back(std::move(argument));
    outer.operands.push_back(std::move(body));
    body = std::move(outer);
  }
  return body;
}
} // namespace graphc::api::structural
