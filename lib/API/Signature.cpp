#include "Refactor.h"
#include "graphc/Semantics/Module.h"
#include <algorithm>

namespace graphc::api::structural {
namespace {
struct Parameter {
  std::optional<size_t> from;
  Value descriptor, initial;
};

Expression cast(Expression source, const Type &type) {
  auto result = generated(Array{"cast", type.value(), Value{}});
  result.operands.emplace_back(std::move(source));
  return result;
}

class Change {
public:
  Change(const Snapshot &snapshot, const Node &node, const Value &step)
      : target(node.id), before(readSignature(snapshot, target)), after(before),
        positions(before.parameters.size()) {
    const auto &original = node.payload.at("interface");
    const auto &params = original.at("params").array();
    if (auto *mapping = step.find("params")) {
      if (mapping->array().size() > MaxParameters)
        throw Error("signature", "at most 8 parameters", target.str());
      for (const auto &item : mapping->array()) {
        if (std::holds_alternative<Object>(item.data)) {
          if (auto *source = item.find("from")) {
            fields(item, {"from", "type"});
            keep(source->unsignedInteger(), params, &item.at("type"));
          } else {
            fields(item, {"type", "default"});
            auto &type = item.at("type");
            auto &value = item.at("default");
            resolveType(snapshot, type).validate(value);
            order.push_back({std::nullopt, type, value});
          }
        } else
          keep(item.unsignedInteger(), params, nullptr);
      }
    } else {
      for (size_t i = 0; i < params.size(); ++i)
        keep(i, params, nullptr);
    }
    Array descriptors;
    for (const auto &entry : order)
      descriptors.push_back(entry.descriptor);
    interface =
        Object{{"params", std::move(descriptors)},
               {"result", step.find("result") ? step.at("result") : original.at("result")}};
    static_cast<CallInterface &>(after) = CallInterface::parse(
        interface, [&](NodeID ref) { return readLayout(snapshot, ref); });
    for (size_t i = 0; i < order.size(); ++i) {
      auto old = order[i].from;
      if (old && before.parameters[*old] != after.parameters[i] &&
          (!before.parameters[*old].numeric() || !after.parameters[i].numeric()))
        throw Error("signature", "automatic parameter conversion requires numeric types",
                    target.str());
    }
    if (before.result != after.result &&
        (!before.result.numeric() || !after.result.numeric()))
      throw Error("signature", "automatic result conversion requires numeric types",
                  target.str());
  }

  Node rewrite(Tree &tree, const Value &step) {
    auto payload = tree.node.payload.object();
    bool subject = tree.node.id == target;
    if (subject) {
      payload["interface"] = interface;
      if (auto *body = step.find("body")) {
        // Explicit replacement bodies use the new argument indices, including
        // recursive calls. Existing obligations still use the old indices.
        payload["body"] = *body;
        return trackExpressions(tree.node,
                                functionNode(target, std::move(payload), tree.node.metadata));
      }
    }
    Expansion budget;
    auto visit = [&](auto &self, Expression &site) -> void {
      for (auto &child : site.operands)
        self(self, child);
      const auto &expr = tree.typed(site);
      if (expr.op == Op::Argument && subject)
        remap(site);
      else if (expr.op == Op::Call && expr.target == target) {
        ++calls;
        site = call(std::move(site), budget);
      }
    };
    visit(visit, tree.body);
    if (subject && before.result != after.result)
      tree.body = cast(std::move(tree.body), after.result);
    return rebuild(tree.node, tree.body, std::move(payload));
  }

  Node obligation(const Node &node) const try {
    if (id(node.payload, "subject") != target)
      throw Error("encoding", "obligation edge does not match the subject");
    auto payload = node.payload.object();
    if (node.kind == NodeKind::Test) {
      checkTest(node.id, node.payload, before);
      if (auto *args = node.payload.find("args")) {
        Array values;
        for (const auto &parameter : order)
          values.push_back(parameter.from ? args->array().at(*parameter.from)
                                          : parameter.initial);
        payload["args"] = std::move(values);
      }
      if (payload.contains("predicate"))
        predicate(payload.at("predicate"));
      return testNode(node.id, std::move(payload), node.metadata);
    }
    // Validate the persisted contract before indexing the mutable copy.
    const auto &original = node.payload.at("contract");
    checkPredicate(original.at("requires"), before, false, "contract.requires");
    checkPostcondition(original.at("ensures"), before);
    auto &spec = std::get<Object>(payload.at("contract").data);
    predicate(spec.at("requires"));
    predicate(spec.at("ensures"));
    if (payload.contains("invariant"))
      predicate(payload.at("invariant"));
    return contractNode(node.id, std::move(payload), node.metadata);
  } catch (const Error &error) {
    throw error.atNode(node.id.str());
  }

  NodeID target;
  Signature before, after;
  size_t calls = 0;

private:
  std::vector<std::optional<size_t>> positions;
  std::vector<Parameter> order;
  Value interface;

  void keep(uint64_t old, const Array &params, const Value *descriptor) {
    if (old >= params.size() || positions[old])
      throw Error("signature", "expected a distinct old parameter index", target.str());
    positions[old] = order.size();
    order.push_back({old, descriptor ? *descriptor : params[old], {}});
  }

  void remap(Expression &site) const {
    auto &args = std::get<Array>(site.operation.data);
    if (args.size() != 2)
      throw Error("signature", "invalid argument reference");
    auto old = args[1].unsignedInteger();
    if (old >= positions.size() || !positions[old])
      throw Error("signature",
                  "removed parameter " + std::to_string(old) + " is still referenced");
    auto index = *positions[old];
    args[1] = index;
    if (before.parameters[old] != after.parameters[index])
      site = cast(std::move(site), before.parameters[old]);
  }

  void predicate(Value &value) const {
    auto tree = detail::split(value, {}, "");
    auto visit = [&](auto &self, Expression &site) -> void {
      if (site.tag() == "arg")
        remap(site);
      else if (site.tag() == "result" && before.result != after.result)
        site = cast(std::move(site), before.result);
      else
        for (auto &child : site.operands)
          self(self, child);
    };
    visit(visit, tree);
    value = assemble(tree);
  }

  // Never elide or reorder an observable evaluation. Reordering reads of
  // already-bound values is safe. All other cases use ordered let bindings.
  bool needsBindings(const std::vector<Expression> &args) const {
    std::optional<size_t> previous;
    bool conversion = false;
    for (size_t i = 0; i < args.size(); ++i) {
      auto index = positions[i];
      conversion |= index && before.parameters[i] != after.parameters[*index];
      auto op = args[i].tag();
      if (op.empty() || op == "arg" || op == "local" || op == "literal" || op == "const")
        continue;
      if (!index || (previous && *index < *previous))
        return true;
      previous = index;
    }
    // A numeric conversion can fail. Finish the original arguments first.
    return conversion && previous.has_value();
  }

  Expression call(Expression site, Expansion &budget) const {
    auto args = std::move(site.operands);
    bool bind = needsBindings(args);
    site.operands.clear();
    auto &operation = std::get<Array>(site.operation.data);
    operation.resize(order.size() + 2);
    for (size_t i = 0; i < order.size(); ++i) {
      const auto &entry = order[i];
      if (!entry.from) {
        auto value = generated(Array{"literal", entry.descriptor, entry.initial});
        budget.charge(value);
        site.operands.push_back(std::move(value));
        continue;
      }
      auto old = *entry.from;
      auto arg =
          bind ? generated(Array{"local", args.size() - old - 1}) : std::move(args.at(old));
      if (before.parameters[old] != after.parameters[i])
        arg = cast(std::move(arg), after.parameters[i]);
      site.operands.push_back(std::move(arg));
    }
    if (before.result != after.result)
      site = cast(std::move(site), before.result);
    return bind ? bindArguments(std::move(args), std::move(site)) : std::move(site);
  }
};
} // namespace

Object changeSignature(Plan &plan, Engine &engine, const Value &step) try {
  auto subject = id(step);
  const auto &snapshot = engine.view();
  requireFunction(snapshot, subject);
  if (!step.find("params") && !step.find("result"))
    throw Error("signature", "provide params or result", subject.str());
  Change change(snapshot, snapshot.at(subject), step);
  std::set<NodeID> owners{subject}, obligations, modules;
  for (auto edge : snapshot.incoming(subject)) {
    const auto &node = snapshot.at(edge.target);
    if (node.kind == NodeKind::Function)
      owners.insert(edge.target);
    if (node.kind == NodeKind::Test || node.kind == NodeKind::Contract)
      obligations.insert(edge.target);
    if (Module::accepts(node))
      modules.insert(edge.target);
  }
  if (!modules.empty())
    (void)publicExports(engine);
  for (auto owner : owners) {
    Tree tree(engine, owner);
    plan.put(change.rewrite(tree, step));
  }
  for (auto uuid : obligations)
    plan.put(change.obligation(snapshot.at(uuid)));

  size_t exports = 0;
  for (auto uuid : modules) {
    const auto &node = snapshot.at(uuid);
    auto module = Module::parse(node.payload);
    for (auto &[label, binding] : module.exports)
      if (binding.target == subject) {
        ++exports;
        binding.signature = change.after;
        for (auto &[contract, revision] : binding.contracts)
          revision = plan.draft.find(contract)->revision;
      }
    plan.put(module.node(uuid, node.metadata));
  }
  return {{"matches", 1},
          {"id", subject.str()},
          {"functions", owners.size()},
          {"calls", change.calls},
          {"obligations", obligations.size()},
          {"exports", exports},
          {"previous", change.before.description()},
          {"signature", change.after.description()}};
} catch (const Error &error) {
  throw error.atNode(id(step).str());
}
} // namespace graphc::api::structural
