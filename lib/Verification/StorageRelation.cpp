#include "Relation.h"
#include <algorithm>
#include <set>

namespace graphc::detail {
namespace {
// This fragment has no binders, storage accesses, calls or I/O. It can be
// lifted out of any context by universally quantifying its free variables.
bool scalar(const Expr &expr) {
  if (expr.type != Type::Bool && expr.type != Type::I64)
    return false;
  switch (expr.op) {
  case Op::Integer:
  case Op::Boolean:
  case Op::Argument:
  case Op::Local:
  case Op::Add:
  case Op::Sub:
  case Op::Mul:
  case Op::Div:
  case Op::Rem:
  case Op::Eq:
  case Op::Ne:
  case Op::Lt:
  case Op::Le:
  case Op::Gt:
  case Op::Ge:
  case Op::And:
  case Op::Or:
  case Op::Not:
  case Op::If:
  case Op::Assert:
  case Op::BitAnd:
  case Op::BitOr:
  case Op::BitXor:
  case Op::Shl:
  case Op::LShr:
  case Op::AShr:
    return std::all_of(expr.inputs.begin(), expr.inputs.end(), scalar);
  default:
    return false;
  }
}

struct Variables {
  std::map<std::pair<Op, int64_t>, size_t> indices;
  std::vector<Type> types;

  void lift(Expr &expr) {
    if (expr.op == Op::Local || expr.op == Op::Argument) {
      auto [it, added] = indices.try_emplace({expr.op, expr.number}, types.size());
      if (added)
        types.push_back(expr.type);
      if (types.size() > MaxParameters || types[it->second] != expr.type)
        throw Error("unsupported", "incompatible scalar inputs in storage comparison");
      expr.op = Op::Argument;
      expr.number = it->second;
    }
    for (auto &child : expr.inputs)
      lift(child);
  }
};

bool sameOperation(const Expr &a, const Expr &b) {
  return a.op == b.op && a.type == b.type && a.number == b.number && a.target == b.target &&
         a.capability == b.capability && a.inputs.size() == b.inputs.size() &&
         (a.op != Op::EmitText || *a.text == *b.text);
}

bool identical(const Expr &a, const Expr &b) {
  return sameOperation(a, b) &&
         std::equal(a.inputs.begin(), a.inputs.end(), b.inputs.begin(), identical);
}

struct Congruence {
  Context &ctx;
  SolverOptions options;
  Array premises{};
  size_t checks = 0;

  void budget() const {
    if (checks + premises.size() >= MaxSubproofs)
      throw Error("unsupported", "too many storage comparison premises");
  }

  // A mismatch in isolation need not be reachable from the enclosing
  // function. Never turn a failed premise into a caller counterexample.
  static void require(Status status) {
    if (status != Status::Proven)
      throw Error("unsupported", "could not establish a storage comparison premise");
  }

  void match(const Expr &a, const Expr &b) {
    if (a.type == b.type && scalar(a) && scalar(b)) {
      if (identical(a, b))
        return;
      budget();
      ++checks;
      Expr x = a, y = b;
      Variables vars;
      vars.lift(x);
      vars.lift(y);
      Signature sig{std::move(vars.types), a.type};
      Program left, right;
      NodeID id{};
      left.functions.emplace(id, Function{id, sig, std::move(x), {}});
      right.functions.emplace(id, Function{id, sig, std::move(y), {}});
      require(comparePrograms(ctx, left, id, right, id, {Op::Boolean, Type::Bool, 1}, options)
                  .status);
      return;
    }
    if (!sameOperation(a, b))
      throw Error("unsupported", "storage operations or their evaluation order differ");
    for (size_t i = 0; i < a.inputs.size(); ++i)
      match(a.inputs[i], b.inputs[i]);
  }
};
} // namespace

SolverResult compareStorage(Context &ctx, const Program &left, NodeID before,
                            const Program &right, NodeID after, SolverOptions options,
                            const std::function<Status(NodeID)> &proveCallee) {
  // Start with identical arenas and output prefixes. Each matching operation
  // observes the same inputs, so its result, guard, cleanup and successor
  // state agree. This also covers both paths of a fallible allocation and
  // every iteration of a loop without assigning a symbolic value to a ticket.
  Congruence proof{ctx, options};
  std::set<NodeID> visited;
  auto visit = [&](auto &self, NodeID first, NodeID second) -> void {
    const auto &a = left.functions.at(first), &b = right.functions.at(second);
    const auto &x = left.closures.at(first), &y = right.closures.at(second);
    if (x.digest == y.digest)
      return;
    if (a.sig != b.sig || a.callees != b.callees)
      throw Error("unsupported", "storage comparison requires matching call interfaces");
    if (x.implementation != y.implementation)
      proof.match(a.body, b.body);
    for (const auto &[id, sig] : a.callees) {
      if (!visited.insert(id).second ||
          left.closures.at(id).digest == right.closures.at(id).digest)
        continue;
      if (sig.effects.memory || sig.effects.output) {
        self(self, id, id);
      } else {
        proof.budget();
        proof.require(proveCallee(id));
        proof.premises.emplace_back(id.str());
      }
    }
  };
  visit(visit, before, after);
  return {Status::Proven,
          {{"mode", "storage_congruence"},
           {"premises", std::move(proof.premises)},
           {"scalar_checks", proof.checks}}};
}
} // namespace graphc::detail
