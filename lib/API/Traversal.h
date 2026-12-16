#pragma once
#include "../Semantics/Body.h"

namespace graphc::api {
// Walk expression sites in source order. The visitor may retain pointers to
// existing values, but must defer mutations until traversal has finished.
template <class V> struct Site {
  V &raw;
  const Expr &expr;
  std::string_view path;
  size_t depth;
  const std::vector<Type> &locals;
};

template <class V, class Visitor>
void visit(V &raw, const Expr &expr, const std::string &path, size_t depth,
           std::vector<Type> &locals, Visitor &visitor) {
  visitor(Site<V>{raw, expr, path, depth, locals});
  if (expr.op == Op::Literal)
    return;
  size_t child = 0;
  detail::eachOperand(raw, [&](V &value, size_t position, std::string_view field) {
    auto before = locals.size();
    if (expr.op == Op::Let && position == 2)
      locals.push_back(expr.inputs.at(0).type);
    if (expr.op == Op::Fold && position == 4) {
      locals.push_back(Type::I64);
      locals.push_back(expr.inputs.at(1).type);
    }
    if (child >= expr.inputs.size())
      throw Error("encoding", "typed expression has missing operands");
    visit(value, expr.inputs[child++], detail::childPath(path, position, field), depth + 1,
          locals, visitor);
    locals.resize(before);
  });
  if (child != expr.inputs.size())
    throw Error("encoding", "typed expression has extra operands");
}
} // namespace graphc::api
