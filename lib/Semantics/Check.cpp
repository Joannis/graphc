#include "../Query/Index.h"
#include "graphc/Semantics/Function.h"
#include <algorithm>

namespace graphc {
namespace {
using enum Type;
void expect(bool condition, std::string message) {
  if (!condition)
    throw Error("type", std::move(message));
}
void pure(const Value &effects) {
  if (!effects.array().empty())
    throw Error("effects", "only pure functions are executable");
}

struct Checker {
  const Signature &sig;
  Context *ctx;
  bool allowResult;
  std::map<NodeID, Signature> calls{};
  size_t remaining = MaxExpressionOperations;
  std::vector<Type> locals{};

  Expr check(const Value &v, size_t depth = 0) {
    if (depth > MaxExpressionDepth || !remaining)
      throw Error("limit", "expression exceeds depth 48 or 4096 operations");
    --remaining;
    if (const auto *n = std::get_if<int64_t>(&v.data))
      return {Op::Integer, I64, *n};
    if (const auto *b = std::get_if<bool>(&v.data))
      return {Op::Boolean, Bool, *b};
    const auto &a = v.array();
    if (a.empty())
      throw Error("operation", "empty operation");
    const auto &op = a[0].string();
    auto arity = [&](size_t n) {
      expect(a.size() == n + 1, "invalid operand count for " + op);
    };
    if (op == "arg") {
      arity(1);
      auto index = a[1].integer();
      expect(index >= 0 && static_cast<size_t>(index) < sig.parameters.size(),
             "argument index out of bounds");
      return {Op::Argument, sig.parameters[index], index};
    }
    if (op == "local") {
      arity(1);
      auto index = a[1].integer();
      expect(index >= 0 && static_cast<size_t>(index) < locals.size(),
             "local index out of scope");
      return {Op::Local, locals.at(locals.size() - 1 - index), index};
    }
    if (op == "let") {
      arity(2);
      auto value = check(a[1], depth + 1);
      locals.push_back(value.type);
      auto body = check(a[2], depth + 1);
      locals.pop_back();
      return {Op::Let, body.type, 0, {}, {std::move(value), std::move(body)}};
    }
    if (op == "fold") {
      arity(4);
      auto limit = a[1].integer();
      expect(limit >= 0 && limit <= MaxIterations, "invalid static loop limit");
      auto count = check(a[2], depth + 1);
      expect(count.type == I64, "iteration count must be i64");
      auto initial = check(a[3], depth + 1);
      locals.push_back(I64);
      locals.push_back(initial.type);
      auto step = check(a[4], depth + 1);
      locals.pop_back();
      locals.pop_back();
      expect(step.type == initial.type, "loop step must preserve the accumulator type");
      return {Op::Fold,
              initial.type,
              limit,
              {},
              {std::move(count), std::move(initial), std::move(step)}};
    }
    if (op == "result") {
      arity(0);
      expect(allowResult, "result is only valid in a postcondition");
      return {Op::Result, sig.result};
    }
    if (op == "call") {
      expect(ctx && a.size() >= 2, "invalid call or call in predicate");
      auto target = NodeID::parse(a[1].string());
      if (!calls.contains(target))
        calls.emplace(target, readSignature(*ctx, target));
      const auto &callee = calls.at(target);
      arity(1 + callee.parameters.size());
      Expr call{Op::Call, callee.result, 0, target};
      for (size_t i = 0; i < callee.parameters.size(); ++i) {
        call.inputs.push_back(check(a[i + 2], depth + 1));
        expect(call.inputs.back().type == callee.parameters[i],
               "incorrect argument type in call to " + target.str());
      }
      return call;
    }
    if (op == "if") {
      arity(3);
      auto condition = check(a[1], depth + 1), yes = check(a[2], depth + 1),
           no = check(a[3], depth + 1);
      expect(condition.type == Bool && yes.type == no.type,
             "if requires a bool and matching branches");
      return {Op::If, yes.type, 0, {}, {std::move(condition), std::move(yes), std::move(no)}};
    }
    if (op == "assert") {
      arity(2);
      expect(ctx != nullptr, "assertions cannot appear in predicates");
      auto condition = check(a[1], depth + 1), value = check(a[2], depth + 1);
      expect(condition.type == Bool, "assertions require bool");
      return {Op::Assert, value.type, 0, {}, {std::move(condition), std::move(value)}};
    }
    if (op == "not") {
      arity(1);
      auto operand = check(a[1], depth + 1);
      expect(operand.type == Bool, "not requires bool");
      return {Op::Not, Bool, 0, {}, {std::move(operand)}};
    }
    for (auto tag : {Op::Add, Op::Sub, Op::Mul, Op::Div, Op::Rem, Op::Eq, Op::Ne, Op::Lt,
                     Op::Le, Op::Gt, Op::Ge, Op::And, Op::Or, Op::BitAnd, Op::BitOr,
                     Op::BitXor, Op::Shl, Op::LShr, Op::AShr}) {
      if (op != name(tag))
        continue;
      arity(2);
      auto lhs = check(a[1], depth + 1), rhs = check(a[2], depth + 1);
      expect(lhs.type == rhs.type, "mismatched operand types for " + op);
      if (tag == Op::And || tag == Op::Or)
        expect(lhs.type == Bool, op + " requires bool");
      else if (tag != Op::Eq && tag != Op::Ne)
        expect(lhs.type == I64, op + " requires i64");
      auto result = (tag == Op::Add || tag == Op::Sub || tag == Op::Mul || tag == Op::Div ||
                     tag == Op::Rem || (tag >= Op::BitAnd && tag <= Op::AShr))
                        ? I64
                        : Bool;
      return {tag, result, 0, {}, {std::move(lhs), std::move(rhs)}};
    }
    throw Error("operation", "unknown operation '" + op + "'");
  }
};

std::string checkFunction(Context &ctx, NodeID id, const Value &) {
  try {
    auto node = ctx.read(id);
    expect(node.kind == NodeKind::Function, "expected a function");
    expect(node.payload.object().size() == 3, "expected interface, body and effects");
    pure(node.payload.at("effects"));
    auto sig = Signature::parse(node.payload.at("interface"));
    Checker checker{sig, &ctx, false};
    auto body = checker.check(node.payload.at("body"));
    expect(body.type == sig.result, "return type mismatch");
    std::vector<Dependency> expected;
    for (const auto &[callee, unused] : checker.calls)
      expected.push_back({callee, DependencyKind::Implementation});
    expect(node.dependencies == expected, "declared edges do not match call targets");
    return Function{id, std::move(sig), std::move(body), std::move(checker.calls)}
        .serialize();
  } catch (const Error &e) {
    if (!e.node.empty())
      throw;
    throw Error(e.code, e.what(), id.str());
  }
}
} // namespace

Signature readSignature(Context &ctx, NodeID id) {
  if (ctx.kind(id) != NodeKind::Function)
    throw Error("type", "expected function", id.str());
  pure(ctx.facet(id, DependencyKind::Effect).at("effects"));
  return Signature::parse(ctx.facet(id, DependencyKind::ABI).at("interface"));
}

Expr checkPredicate(const Value &predicate, const Signature &sig, bool allowResult) {
  Checker checker{sig, nullptr, allowResult};
  auto expr = checker.check(predicate);
  expect(expr.type == Bool, "predicate must be boolean");
  return expr;
}
void registerSemantics(Engine &engine) {
  engine.define("type_check", GRAPHC_TYPE_VERSION, Object{{"semantics", SemanticsVersion}}, checkFunction);
  detail::ResultIndex::enable(engine, "types", "1", {"type_check"});
}

} // namespace graphc
