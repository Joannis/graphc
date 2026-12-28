#include "Structural.h"
#include "graphc/Verification/Component.h"
#include <algorithm>

namespace graphc::api::structural {
void fields(const Value &args, std::initializer_list<std::string_view> allowed) {
  for (const auto &[key, value] : args.object())
    if (std::ranges::find(allowed, key) == allowed.end())
      throw Error("field", "unexpected field " + key);
}

void requireFunction(const Snapshot &snapshot, NodeID subject) {
  if (snapshot.at(subject).kind != NodeKind::Function)
    throw Error("type", "expected a function", subject.str());
}

std::set<NodeID> references(const Value &args, std::string_view key) {
  std::set<NodeID> result;
  if (auto *values = args.find(key)) {
    if (values->array().empty() || values->array().size() > 16384)
      throw Error("limit", std::string(key) + " needs 1..16384 UUIDs");
    for (const auto &v : values->array()) {
      auto ref = NodeID::parse(v.string());
      if (!result.insert(ref).second)
        throw Error("field", "duplicate UUID in " + std::string(key), ref.str());
    }
  }
  return result;
}

std::vector<NodeID> functions(const Snapshot &snapshot, const Value &args,
                              std::optional<NodeID> target) {
  if (!!args.find("id") + !!args.find("ids") + !!args.find("module") > 1)
    throw Error("field", "choose one of id, ids or module");
  auto scope = references(args, "ids");
  if (args.find("id"))
    scope.insert(id(args));
  for (auto subject : scope)
    requireFunction(snapshot, subject);
  if (args.find("module")) {
    auto members = moduleSnapshot(snapshot, id(args, "module")).select({NodeKind::Function});
    scope.insert(members.begin(), members.end());
  }
  if (target) {
    std::set<NodeID> hits;
    for (auto edge : snapshot.incoming(*target))
      if ((scope.empty() || scope.contains(edge.target)) &&
          (edge.kind == DependencyKind::Implementation ||
           edge.kind == DependencyKind::Resource) &&
          snapshot.at(edge.target).kind == NodeKind::Function)
        hits.insert(edge.target);
    return {hits.begin(), hits.end()};
  }
  if (scope.empty() && !args.find("module"))
    return snapshot.select({NodeKind::Function});
  return {scope.begin(), scope.end()};
}

size_t bindings(const Expression &source, size_t operand) {
  if ((source.tag() == "let" || source.tag() == "mut" || source.tag() == "try_alloc") &&
      operand == 1)
    return 1;
  if (source.tag() == "fold" && operand == 2)
    return 2;
  if (source.tag() == "each" && operand == 2)
    return 3;
  return 0;
}

size_t bounded(const Value &args, std::string_view field, size_t fallback, size_t maximum) {
  auto *node = args.find(field);
  if (!node)
    return fallback;
  auto n = node->unsignedInteger();
  if (!n || n > maximum)
    throw Error("range", std::string(field) + " must be in 1.." + std::to_string(maximum));
  return static_cast<size_t>(n);
}

Type resolveType(const Snapshot &snapshot, const Value &descriptor) {
  return Type::parse(descriptor, [&](NodeID ref) { return readLayout(snapshot, ref); });
}

Tree::Tree(Engine &engine, NodeID subject)
    : node(engine.view().at(subject)),
      function(Function::deserialize(engine.run("type_check", subject).bytes)),
      body(detail::split(node.payload.at("body"), expressionIDs(node), "")) {
  // A local is identified by its binder and slot, even in two sibling scopes
  // where the same de Bruijn index denotes different values.
  std::vector<std::pair<NodeID, size_t>> scope;
  auto index = [&](auto &self, const Expression &site, const Expr &typed,
                   const Value &value) -> void {
    types.emplace(site.id, &typed);
    raw.emplace(site.id, &value);
    if (typed.op == Op::Local)
      locals.emplace(site.id, scope.at(scope.size() - 1 - static_cast<size_t>(typed.number)));
    size_t i = 0;
    detail::eachOperand(value, [&](const Value &operand, size_t, std::string_view) {
      auto bound = scope.size();
      for (size_t j = 0; j < bindings(site, i); ++j)
        scope.emplace_back(site.id, j);
      self(self, site.operands.at(i), typed.inputs.at(i), operand);
      scope.resize(bound);
      ++i;
    });
  };
  index(index, body, function.body, node.payload.at("body"));
}

bool Tree::sameCapture(const Expression &left, const Expression &right, size_t depth) const {
  if (left.operation != right.operation || typed(left).type != typed(right).type ||
      left.operands.size() != right.operands.size())
    return false;
  if (typed(left).op == Op::Local && static_cast<size_t>(typed(left).number) >= depth)
    return locals.at(left.id) == locals.at(right.id);
  for (size_t i = 0; i < left.operands.size(); ++i)
    if (!sameCapture(left.operands[i], right.operands[i], depth + bindings(left, i)))
      return false;
  return true;
}

const Shape &Tree::shape(const Expression &site) {
  auto [it, fresh] = shapes.try_emplace(site.id, Shape{{}, 1});
  if (fresh) {
    Array children;
    for (const auto &operand : site.operands) {
      auto &child = shape(operand);
      it->second.size += child.size;
      children.emplace_back(child.key.hex());
    }
    it->second.key =
        hash("structural-expression",
             encode(Array{1, site.operation, typed(site).type.value(), std::move(children)}));
  }
  return it->second;
}

Object Tree::describe(const Expression &site, bool verbose) const {
  const auto &expr = typed(site);
  Object row{{"id", node.id.str()},
             {"revision", node.revision.hex()},
             {"expression_id", site.id.str()},
             {"path", site.path},
             {"operation", name(expr.op)},
             {"type", expr.type.value()}};
  if (expr.hasTarget())
    row["target"] = expr.target.str();
  if (expr.op == Op::External)
    row["capability"] = expr.capability;
  if (expr.op == Op::Argument || expr.op == Op::Local)
    row["index"] = expr.number;
  if (verbose)
    row["body"] = *raw.at(site.id);
  return row;
}

Filter::Filter(const Snapshot &snapshot, const Value &args)
    : operation(text(args, "operation")), capability(text(args, "capability")) {
  if (args.find("operation")) {
    bool found = false;
    for (int i = 0; i <= static_cast<int>(Op::Base64DecodeInto); ++i)
      found |= operation == name(static_cast<Op>(i));
    if (!found)
      throw Error("operation", "unknown expression operation " + operation);
  }
  if (args.find("target")) {
    if (!operation.empty() && operation != "call" && operation != "const")
      throw Error("field", "target filters only call and const expressions");
    target = id(args, "target");
  }
  if (args.find("capability")) {
    if (!validCapability(capability))
      throw Error("capability", "invalid capability name");
    if (target || (!operation.empty() && operation != "external"))
      throw Error("field", "capability filters only external expressions");
  }
  if (auto *descriptor = args.find("type"))
    type = resolveType(snapshot, *descriptor);
}

bool Filter::accepts(const Expr &expr) const {
  return (operation.empty() || operation == name(expr.op)) && (!type || *type == expr.type) &&
         (!target || (expr.hasTarget() && expr.target == *target)) &&
         (capability.empty() || (expr.op == Op::External && expr.capability == capability));
}

Selector::Selector(const Snapshot &snapshot, const Value &args) : filter(snapshot, args) {
  reference = filter.target;
  if (args.find("expression_id")) {
    if (!args.find("id"))
      throw Error("field", "expression_id requires the function id");
    occurrence = id(args, "expression_id");
    (void)expressionPath(snapshot.at(id(args)), args);
  }
  if (auto *key = args.find("group"))
    group = Digest::parse(key->string());
  if (auto *value = args.find("pattern")) {
    auto source = detail::split(*value, {}, "");
    pattern = parse(snapshot, source);
    if (pattern->hole && pattern->hole->filter.target)
      reference = pattern->hole->filter.target;
    if (source.tag() == "call" || source.tag() == "const")
      reference = NodeID::parse(source.operation.array()[1].string());
  }
}

std::vector<NodeID> Selector::candidates(const Snapshot &snapshot, const Value &args) const {
  return functions(snapshot, args, reference);
}

Selector::Pattern Selector::parse(const Snapshot &snapshot, const Expression &source) {
  Pattern result;
  const auto &value = source.operation;
  if (std::holds_alternative<Object>(value.data)) {
    fields(value, {"bind", "any", "operation", "type", "target", "capability"});
    if (value.object().empty() || (value.find("any") && !flag(value, "any")))
      throw Error("pattern", "use {\"any\":true} for an anonymous wildcard");
    auto label = text(value, "bind");
    if (value.find("bind")) {
      if (!Type::validLabel(label))
        throw Error("pattern", "invalid binding name");
      names.insert(label);
    }
    result.hole.emplace(Hole{Filter(snapshot, value), label});
  } else {
    if (value.isNull() || std::holds_alternative<std::string>(value.data))
      throw Error("pattern", "expected a source expression or wildcard");
    if (std::holds_alternative<Array>(value.data)) {
      auto op = source.tag();
      if (op.empty() ||
          ((op == "call" || op == "external" || op == "const") && value.array().size() < 2))
        throw Error("pattern", "missing operation or target");
      Filter(snapshot, Object{{"operation", op}});
      if (op == "call" || op == "const")
        (void)NodeID::parse(value.array()[1].string());
      if (op == "external" && !validCapability(value.array()[1].string()))
        throw Error("capability", "invalid capability name");
    }
    result.operation = value;
    for (const auto &operand : source.operands)
      result.children.push_back(parse(snapshot, operand));
  }
  return result;
}

bool Selector::match(const Pattern &part, const Tree &tree, const Expression &site,
                     size_t depth, Captures &bindingsFound) const {
  if (part.hole) {
    if (!part.hole->filter.accepts(tree.typed(site)))
      return false;
    if (part.hole->bind.empty())
      return true;
    auto [existing, fresh] = bindingsFound.emplace(part.hole->bind, Capture{&site, depth});
    if (fresh)
      return true;
    if (!tree.sameCapture(*existing->second.site, site))
      return false;
    existing->second.repeated.push_back(&site);
    return true;
  }
  if (part.operation != site.operation || part.children.size() != site.operands.size())
    return false;
  for (size_t i = 0; i < part.children.size(); ++i)
    if (!match(part.children[i], tree, site.operands[i], depth + bindings(site, i),
               bindingsFound))
      return false;
  return true;
}

bool Selector::matches(Tree &tree, const Expression &site, Captures &found) const {
  return (!occurrence || *occurrence == site.id) && filter.accepts(tree.typed(site)) &&
         (!group || *group == tree.shape(site).key) &&
         (!pattern || match(*pattern, tree, site, 0, found));
}
} // namespace graphc::api::structural
