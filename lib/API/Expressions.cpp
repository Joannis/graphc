#include "graphc/Graph/Expressions.h"
#include "../Graph/ExpressionTree.h"
#include "../Semantics/Sites.h"
#include "Internal.h"
#include "Traversal.h"
#include <algorithm>

namespace graphc::api {
namespace {
// Build each direction at most once per operation. Path-only replacements
// need neither index, and a page of rows usually needs just the forward map.
class ExpressionLookup {
public:
  explicit ExpressionLookup(const Node &subject) : subject(subject) {}

  NodeID at(std::string_view path) {
    auto it = ids().find(path);
    if (it == ids().end())
      throw Error("corrupt", "missing expression identity", subject.id.str());
    return it->second;
  }

  std::string path(const Value &selector) {
    auto *key = selector.find("expression_id");
    if (!key)
      return text(selector, "path");
    NodeID uuid;
    try {
      uuid = NodeID::parse(key->string());
    } catch (const Error &error) {
      throw error.atNode(subject.id.str());
    }
    if (paths.empty())
      for (const auto &[path, id] : ids())
        if (!paths.emplace(id, path).second)
          throw Error("corrupt", "duplicate expression identity", subject.id.str());
    auto found = paths.find(uuid);
    if (found == paths.end())
      throw Error("path", "expression_id does not select an expression", subject.id.str());
    return std::string(found->second);
  }

private:
  const ExpressionIDs &ids() {
    if (!forward)
      forward = expressionIDs(subject);
    return *forward;
  }

  const Node &subject;
  std::optional<ExpressionIDs> forward;
  std::map<NodeID, std::string_view> paths;
};

Value describeSite(const Site<const Value> &site, NodeID identity) {
  const auto &expr = site.expr;
  Object row{{"expression_id", identity.str()},
             {"path", site.path},
             {"operation", name(expr.op)},
             {"type", name(expr.type)}};
  switch (expr.op) {
  case Op::Integer:
  case Op::Boolean:
    row["value"] = site.raw;
    break;
  case Op::Literal:
    if (expr.type.scalar())
      row["value"] =
          std::holds_alternative<Array>(site.raw.data) ? site.raw.array().at(2) : site.raw;
    break;
  case Op::Vector:
  case Op::String:
    row["capacity"] = expr.type.length();
    break;
  case Op::Argument:
  case Op::Local:
    row["index"] = expr.number;
    break;
  case Op::Fold:
    row["maximum"] = expr.number;
    break;
  case Op::Call:
  case Op::Constant:
    row["target"] = expr.target.str();
    break;
  case Op::External:
    row["capability"] = expr.capability;
    break;
  case Op::Variant:
  case Op::IsCase:
  case Op::CaseField:
    row["case"] = site.raw.array().at(2);
    if (expr.op == Op::CaseField)
      row["field"] = site.raw.array().at(3);
    break;
  case Op::Field:
  case Op::PutField:
  case Op::SortBy:
  case Op::With:
    row["field"] = site.raw.array().at(2);
    break;
  default:
    break;
  }
  return row;
}

using Replacements = std::map<std::string, const Value *, std::less<>>;

void applyReplacements(Value &body, const std::string &path, size_t depth,
                       Replacements &pending) {
  if (auto match = pending.find(path); match != pending.end()) {
    body = *match->second;
    pending.erase(match);
    // Do not traverse replacements. Every edit addresses the original revision.
    return;
  }
  if (pending.empty() || depth >= MaxExpressionDepth)
    return;
  detail::eachOperand(body, [&](Value &value, size_t position, std::string_view field) {
    applyReplacements(value, detail::childPath(path, position, field), depth + 1, pending);
  });
}
} // namespace

std::string expressionPath(const Node &subject, const Value &selector) {
  return ExpressionLookup(subject).path(selector);
}

Value expressions(Engine &engine, const Value &args) {
  auto subject = id(args);
  const auto &node = engine.view().at(subject);
  if (node.kind != NodeKind::Function)
    throw Error("type", "expected a function", subject.str());
  ExpressionLookup lookup(node);
  auto root = lookup.path(args);
  if (auto *number = args.find("site")) {
    try {
      root = detail::sourceLocation("body", node.payload.at("body"), number->integer()).path;
    } catch (const Error &) {
      throw Error("path", "site does not select an expression", subject.str());
    }
  }
  auto prefix = root + "/";
  auto filter = text(args, "operation");
  std::optional<NodeID> target;
  if (args.find("target"))
    target = id(args, "target");
  if (target && !filter.empty() && filter != "call" && filter != "const")
    throw Error("field", "target filters only call and const expressions", subject.str());
  auto depth = args.find("depth") ? static_cast<uint64_t>(args.at("depth").integer())
                                  : MaxExpressionDepth;
  if (depth > MaxExpressionDepth)
    throw Error("range", "expected expression depth 0..48", subject.str());
  auto function = Function::deserialize(engine.run("type_check", subject).bytes);
  auto header = summary(node).object();
  Page page(args);
  std::optional<size_t> first;
  auto accept = [&](const Site<const Value> &site) {
    if (site.path == root) {
      first = site.depth;
      if (flag(args, "verbose")) {
        Array bound;
        for (auto it = site.locals.rbegin(); it != site.locals.rend(); ++it)
          bound.push_back(it->value());
        header["body"] = site.raw;
        header["type"] = site.expr.type.value();
        Object scope{{"params", function.sig.value().at("params")},
                     {"locals", std::move(bound)},
                     {"effects", function.sig.effects.value()}};
        if (!function.sig.capabilities.empty())
          scope["capabilities"] = capabilityTable(function.sig.capabilities);
        header["scope"] = std::move(scope);
      }
    } else if (!first || !site.path.starts_with(prefix) || site.depth > *first + depth)
      return;
    if (!filter.empty() && filter != name(site.expr.op))
      return;
    if (target && (!site.expr.hasTarget() || site.expr.target != *target))
      return;
    page.append([&] { return describeSite(site, lookup.at(site.path)); });
  };
  std::vector<Type> locals;
  visit(node.payload.at("body"), function.body, "", 0, locals, accept);
  if (!first)
    throw Error("path", "path does not select an expression", subject.str());
  if (flag(args, "verbose"))
    header["stats"] = statistics(engine);
  return std::move(page).finish(std::move(header));
}

Value expressionDiff(const Snapshot &base, const Snapshot &candidate, const Value &args) {
  using detail::Expression;
  auto subject = id(args);
  Object header{{"id", subject.str()},
                {"base", base.id()},
                {"commit", candidate.id()},
                {"snapshot", candidate.digest().hex()}};
  auto read = [&](const Snapshot &view, const char *field) -> std::optional<Expression> {
    auto *node = view.find(subject);
    if (!node)
      return std::nullopt;
    auto ids = expressionIDs(*node);
    header[field] = node->revision.hex();
    return detail::split(node->payload.at("body"), ids, "");
  };
  auto before = read(base, "previous"), after = read(candidate, "revision");
  if (!before && !after)
    throw Error("missing_node", "unknown function in both views", subject.str());
  struct Pair {
    const Expression *old = nullptr, *now = nullptr;
  };
  std::map<NodeID, Pair> pairs;
  auto collect = [&](auto &self, const Expression &expr, auto member) -> void {
    pairs[expr.id].*member = &expr;
    for (const auto &operand : expr.operands)
      self(self, operand, member);
  };
  if (before)
    collect(collect, *before, &Pair::old);
  if (after)
    collect(collect, *after, &Pair::now);
  auto describe = [](const Expression &expr) {
    Object info{{"path", expr.path}};
    if (auto op = expr.tag(); !op.empty())
      info["operation"] = op;
    else {
      info["operation"] = std::holds_alternative<bool>(expr.operation.data)      ? "boolean"
                          : std::holds_alternative<int64_t>(expr.operation.data) ? "integer"
                                                                                 : "literal";
      info["value"] = expr.operation;
    }
    return info;
  };
  Page rows(args);
  for (auto &[uid, sites] : pairs) {
    auto [old, now] = sites;
    Array changes;
    if (!old || !now)
      changes.emplace_back(now ? "added" : "removed");
    else {
      if (old->path != now->path)
        changes.emplace_back("moved");
      if (old->operation != now->operation)
        changes.emplace_back("operation");
      // Compare just the immediate edges. Changing one literal should not
      // cause every enclosing expression to appear in the diff.
      if (!std::ranges::equal(old->operands, now->operands, std::ranges::equal_to{},
                              &Expression::id, &Expression::id))
        changes.emplace_back("operands");
    }
    if (!changes.empty())
      rows.append([&] {
        Object row{{"expression_id", uid.str()}, {"changes", std::move(changes)}};
        if (old)
          row["before"] = describe(*old);
        if (now)
          row["after"] = describe(*now);
        return row;
      });
  }
  return std::move(rows).finish(std::move(header));
}

std::vector<std::string> patchBody(Value &body, const Array &edits, const Node &subject) {
  if (edits.empty() || edits.size() > 256)
    throw Error("limit", "expected 1..256 expression edits", subject.id.str());
  ExpressionLookup lookup(subject);
  std::vector<std::string> paths;
  paths.reserve(edits.size());
  Replacements pending;
  for (const auto &edit : edits) {
    if (edit.object().size() != 2 || !edit.find("body") ||
        (!edit.find("path") && !edit.find("expression_id")))
      throw Error("field", "each edit requires body and either path or expression_id",
                  subject.id.str());
    paths.push_back(lookup.path(edit));
    if (!pending.emplace(paths.back(), &edit.at("body")).second)
      throw Error("path", "duplicate expression edit", subject.id.str());
  }
  applyReplacements(body, "", 0, pending);
  if (!pending.empty())
    throw Error("path", "overlapping or unknown expression path: " + pending.begin()->first,
                subject.id.str());
  return paths;
}
} // namespace graphc::api
