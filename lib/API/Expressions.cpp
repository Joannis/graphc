#include "../Semantics/Sites.h"
#include "Internal.h"
#include "Traversal.h"

namespace graphc::api {
namespace {
Value describeSite(const Site<const Value> &site) {
  const auto &expr = site.expr;
  Object row{{"path", site.path}, {"operation", name(expr.op)}, {"type", name(expr.type)}};
  switch (expr.op) {
  case Op::Integer:
  case Op::Boolean:
    row["value"] = site.raw;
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
  case Op::Field:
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

Value expressions(Engine &engine, const Value &args) {
  auto subject = id(args);
  const auto &node = engine.view().at(subject);
  if (node.kind != NodeKind::Function)
    throw Error("type", "expected a function", subject.str());
  auto root = text(args, "path");
  if (auto *number = args.find("site")) {
    if (args.find("path"))
      throw Error("field", "select an expression by path or site", subject.str());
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
        header["scope"] = Object{{"params", function.sig.value().at("params")},
                                 {"locals", std::move(bound)},
                                 {"effects", function.sig.effects.value()}};
      }
    } else if (!first || !site.path.starts_with(prefix) || site.depth > *first + depth)
      return;
    if (!filter.empty() && filter != name(site.expr.op))
      return;
    if (target && (!site.expr.hasTarget() || site.expr.target != *target))
      return;
    page.append([&] { return describeSite(site); });
  };
  std::vector<Type> locals;
  visit(node.payload.at("body"), function.body, "", 0, locals, accept);
  if (!first)
    throw Error("path", "path does not select an expression", subject.str());
  if (flag(args, "verbose"))
    header["stats"] = statistics(engine);
  return std::move(page).finish(std::move(header));
}

void patchBody(Value &body, const Array &edits, NodeID subject) {
  if (edits.empty() || edits.size() > 256)
    throw Error("limit", "expected 1..256 expression edits", subject.str());
  Replacements pending;
  for (const auto &edit : edits) {
    if (edit.object().size() != 2)
      throw Error("field", "expected path and body in each expression edit", subject.str());
    const auto &path = edit.at("path").string();
    if (!pending.emplace(path, &edit.at("body")).second)
      throw Error("path", "duplicate expression edit", subject.str());
  }
  applyReplacements(body, "", 0, pending);
  if (!pending.empty())
    throw Error("path", "overlapping or unknown expression path: " + pending.begin()->first,
                subject.str());
}
} // namespace graphc::api
