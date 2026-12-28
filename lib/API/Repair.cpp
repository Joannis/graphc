#include "Construction.h"
#include "Library.h"
#include "Mutation.h"
#include <algorithm>
#include <limits>
#include <ranges>
#include <vector>

namespace graphc::api::mutation {
bool contains(std::string_view root, std::string_view path) {
  return path.starts_with(root) && (root.size() == path.size() || path[root.size()] == '/');
}

// Substitute only expression values. Argument indices, types, record field
// names and loop ceilings are attributes and must never become literals.
std::vector<Edit> grammar(const Node &subject, const Function &fn, const Value &request,
                          const std::vector<int64_t> &constants, size_t limit) {
  auto focus = expressionPath(subject, request);
  bool found = false;
  std::vector<Type> locals;
  std::vector<Edit> result;
  auto offer = [&](Site<const Value> site) {
    found |= focus == site.path;
    if (!contains(focus, site.path) || result.size() >= limit)
      return;
    auto &source = site.raw;
    auto add = [&](Value body) {
      if (body != source && result.size() < limit)
        result.push_back({std::string(site.path), std::move(body)});
    };
    if (site.expr.op == Op::Boolean)
      add(!source.boolean());
    if (site.expr.op == Op::Integer || site.expr.op == Op::Literal) {
      bool typed = std::holds_alternative<Array>(source.data);
      auto &number = typed ? source.array().at(2) : source;
      if (site.expr.type.kind() != Type::Kind::Integer ||
          !std::holds_alternative<int64_t>(number.data))
        return;
      auto x = number.integer();
      std::vector<int64_t> seen;
      seen.reserve(constants.size() + 5);
      auto literal = [&](int64_t n) {
        if (std::ranges::find(seen, n) != seen.end())
          return;
        seen.push_back(n);
        add(typed ? Value(Array{"literal", source.array().at(1), n}) : Value(n));
      };
      if (x != std::numeric_limits<int64_t>::min())
        literal(x - 1);
      if (x != std::numeric_limits<int64_t>::max())
        literal(x + 1);
      for (auto k : constants)
        literal(k);
      for (auto k : {0, 1, -1})
        literal(k);
      return;
    }
    if (site.expr.op == Op::Argument)
      for (size_t arg = 0; arg < fn.sig.parameters.size(); ++arg)
        if (fn.sig.parameters[arg] == site.expr.type)
          add(Array{"arg", arg});
    if (site.expr.op == Op::If) {
      auto &term = source.array();
      add(Array{"if", term[1], term[3], term[2]});
    }
    if (site.expr.inputs.size() != 2 || !std::holds_alternative<Array>(source.data))
      return;
    auto &operands = source.array();
    if (operands.size() != 3)
      return;
    auto family = [&](std::initializer_list<std::string_view> tags) {
      if (std::ranges::find(tags, operands[0].string()) == tags.end())
        return;
      for (auto tag : tags)
        add(Array{tag, operands[1], operands[2]});
    };
    family({"add", "sub", "mul", "div", "rem"});
    family({"lt", "le", "gt", "ge", "eq", "ne"});
    family({"and", "or"});
  };
  visit(subject.payload.at("body"), fn.body, "", 0, locals, offer);
  if (!found)
    throw Error("path", "mutation focus not in function body", subject.id.str());
  return result;
}
} // namespace graphc::api::mutation

namespace graphc::api {
Value repair(Store &store, const Snapshot &snapshot, const SessionOptions &options,
             const Value &args, InvocationControl control) {
  auto subject = id(args);
  if (auto lock = packages::installed(snapshot); lock && lock->owners.contains(subject))
    throw Error("package", "repair a local implementation before publishing", subject.str());
  auto &node = snapshot.at(subject);
  if (node.kind != NodeKind::Function)
    throw Error("kind", "repair expects a function", subject.str());
  const auto &request = args.find("request") ? args.at("request") : Value(Object{});
  for (auto &[key, value] : request.object())
    if (key != "candidates" && key != "attempts" && key != "edits" && key != "path" &&
        key != "expression_id")
      throw Error("field", "unknown repair field: " + key);
  if (request.find("path") && request.find("expression_id"))
    throw Error("field", "select a single repair focus");
  auto edits = construction::bound(request, "edits", 1, 2);
  Engine engine(store, snapshot, options.cache, control);
  registerVerification(engine, options.target, options.runner, options.solver);
  (void)library::checkResolutions(engine, options.policy, subject);
  auto fn = Function::deserialize(engine.run("type_check", subject).bytes);
  if (fn.sig.effects != Effects{} || !fn.callees.empty() || !fn.sig.capabilities.empty() ||
      fn.sig.hasCollections() || fn.taskGroup)
    throw Error("unsupported", "repair expects a pure call-free inline function",
                subject.str());
  if (encode(node.payload.at("body")).size() > 32768)
    throw Error("limit", "repair body exceeds 32 KiB", subject.str());

  construction::Search search(store, engine, options, subject, request);
  bool concrete = false, proven = true;
  Array initial;
  std::vector<int64_t> constants;
  for (auto obligation : obligationsFor(snapshot, subject)) {
    const auto &spec = snapshot.at(obligation);
    if (spec.kind != NodeKind::Contract || id(spec.payload, "subject") != subject)
      continue;
    if (initial.size() == 32)
      throw Error("limit", "repair expects at most 32 contracts", subject.str());
    auto e = checkObligation(engine, obligation);
    initial.emplace_back(
        Object{{"id", obligation.str()}, {"status", name(e.status)}, {"key", e.key.hex()}});
    proven &= e.status == Status::Proven;
    if (!search.learn(e, snapshot))
      continue;
    concrete = true;
    auto &post = spec.payload.at("contract").at("ensures");
    auto expr = checkPostcondition(post, fn.sig);
    std::vector<Type> locals;
    auto collect = [&](Site<const Value> site) {
      if (constants.size() < 16 && site.expr.op == Op::Integer)
        constants.push_back(site.raw.integer());
    };
    visit(post, expr, "", 0, locals, collect);
  }
  auto finish = [&](std::string_view reason) {
    control.check();
    auto result = search.response(reason);
    result["contracts"] = std::move(initial);
    result["authority"] = "implementation";
    result["stats"] = statistics(engine, flag(args, "verbose"));
    return Value(std::move(result));
  };
  if (!concrete)
    return finish(initial.empty() ? "missing_contract"
                  : proven        ? "already_proven"
                                  : "no_concrete_witness");

  auto mutations = mutation::grammar(node, fn, request, constants);
  auto test = [&](Array patches) {
    return search.propose({Object{{"op", "graph.mutate"},
                                  {"args", Object{{"id", subject.str()},
                                                  {"if_revision", node.revision.hex()},
                                                  {"edits", std::move(patches)}}}}});
  };
  for (auto &item : mutations)
    if (search.exhausted() || test({item.value()}))
      return finish("unresolved");
  if (edits == 2)
    for (size_t i = 0; i < mutations.size(); ++i)
      for (size_t j = i + 1; j < mutations.size(); ++j) {
        auto &first = mutations[i], &second = mutations[j];
        if (!mutation::contains(first.path, second.path) &&
            !mutation::contains(second.path, first.path) &&
            (search.exhausted() || test({first.value(), second.value()})))
          return finish("unresolved");
      }
  return finish("unresolved");
}
} // namespace graphc::api
