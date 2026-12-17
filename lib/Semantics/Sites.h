#pragma once
#include "Body.h"

namespace graphc::detail {
// Sites are one-based source preorder positions within a single revision.
// Synthetic lanes of a literal have no independent source expression.
template <class Visitor> void eachExpression(const Expr &expr, const Visitor &visit) {
  visit(expr);
  if (!expr.literal())
    for (const auto &operand : expr.inputs)
      eachExpression(operand, visit);
}

inline size_t expressionSite(const Expr &root, const Expr &target) {
  size_t position = 0, match = 0;
  eachExpression(root, [&](const Expr &expr) {
    ++position;
    if (&expr == &target)
      match = position;
  });
  return match;
}

// Follow the same raw operand traversal as graph.expressions, including
// sorted record fields. The caller retains ownership of root.
inline const Value &sourceExpression(const Value &root, size_t site) {
  if (!site || site > MaxExpressionOperations)
    throw Error("encoding", "invalid expression site");
  const Value *match = nullptr;
  auto find = [&](auto &self, const Value &expr, size_t depth) -> void {
    if (depth > MaxExpressionDepth)
      throw Error("encoding", "expression site exceeds maximum depth");
    if (!--site) {
      match = &expr;
      return;
    }
    eachOperand(expr, [&](const Value &operand, size_t, std::string_view) {
      if (!match)
        self(self, operand, depth + 1);
    });
  };
  find(find, root, 0);
  if (!match)
    throw Error("encoding", "expression site outside source");
  return *match;
}

inline DiagnosticLocation sourceLocation(std::string_view field, const Value &root,
                                         size_t site) {
  auto result = location(field, root, sourceExpression(root, site));
  if (!result)
    throw Error("encoding", "cannot locate expression site");
  return std::move(*result);
}
} // namespace graphc::detail
