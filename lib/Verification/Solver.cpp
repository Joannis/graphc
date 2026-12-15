#include "Solver.h"
#include <bit>
#include <limits>
#include <z3++.h>

namespace graphc::detail {
namespace {
using Term = z3::expr;
using Terms = std::vector<Term>;

struct Failure {
  Term condition;
  std::string reason;
};

class Translation {
public:
  Translation(z3::context &context, const std::map<NodeID, Specification> &callees)
      : z(context), callees(callees), assumptions(z.bool_val(true)) {}
  Term variable(std::string name, Type type) {
    return type == Type::I64 ? z.bv_const(name.c_str(), 64) : z.bool_const(name.c_str());
  }

  // 'live' is the set of executions that reached this expression without
  // an earlier violation. Evaluate strict operands left to right.
  Term eval(const Expr &expr, const Terms &args, const Term *result, Term &live,
            bool record = true) {
    if (!budget--)
      throw Error("unsupported", "expanded formula exceeds 65536 operations");
    auto child = [&](size_t index) {
      return eval(expr.inputs.at(index), args, result, live, record);
    };
    switch (expr.op) {
    case Op::Integer:
      return z.bv_val(expr.number, 64);
    case Op::Boolean:
      return z.bool_val(expr.number != 0);
    case Op::Argument:
      return args.at(expr.number);
    case Op::Result:
      if (!result)
        throw Error("contract", "unbound result");
      return *result;
    case Op::Assert: {
      auto condition = child(0);
      require(live, condition, "assertion", record);
      return child(1);
    }
    case Op::If: {
      auto condition = child(0);
      auto yesPath = live && condition;
      auto noPath = live && !condition;
      auto yes = eval(expr.inputs.at(1), args, result, yesPath, record);
      auto no = eval(expr.inputs.at(2), args, result, noPath, record);
      live = yesPath || noPath;
      return z3::ite(condition, yes, no);
    }
    case Op::Not:
      return !child(0);
    case Op::Call: {
      Terms actuals;
      for (size_t i = 0; i < expr.inputs.size(); ++i)
        actuals.push_back(child(i));
      const auto &spec = callees.at(expr.target);
      auto pre = eval(spec.pre, actuals, nullptr, live);
      require(live, pre, "callee_precondition", true);
      auto fresh = variable("return_" + std::to_string(calls++), expr.type);
      // The callee has already established safety and its postcondition on
      // every input satisfying its precondition. Do not constrain other paths.
      auto defined = z.bool_val(true);
      auto post = eval(spec.post, actuals, &fresh, defined, false);
      assumptions = assumptions && z3::implies(live, defined && post);
      return fresh;
    }
    default:
      break;
    }
    auto lhs = child(0);
    auto rhs = child(1);
    switch (expr.op) {
    case Op::Add:
      return lhs + rhs;
    case Op::Sub:
      return lhs - rhs;
    case Op::Mul:
      return lhs * rhs;
    case Op::Div:
    case Op::Rem: {
      auto nonzero = rhs != z.bv_val(0, 64);
      auto overflow =
          lhs == z.bv_val(std::numeric_limits<int64_t>::min(), 64) && rhs == z.bv_val(-1, 64);
      require(live, nonzero && !overflow, "division", record);
      return expr.op == Op::Div ? lhs / rhs : z3::srem(lhs, rhs);
    }
    case Op::Eq:
      return lhs == rhs;
    case Op::Ne:
      return lhs != rhs;
    case Op::Lt:
      return z3::slt(lhs, rhs);
    case Op::Le:
      return z3::sle(lhs, rhs);
    case Op::Gt:
      return z3::sgt(lhs, rhs);
    case Op::Ge:
      return z3::sge(lhs, rhs);
    case Op::And:
      return lhs && rhs;
    case Op::Or:
      return lhs || rhs;
    default:
      throw Error("unsupported", "operation outside the bit-vector fragment");
    }
  }

  void require(Term &live, const Term &condition, const char *reason, bool record) {
    if (record)
      failures.push_back({live && !condition, reason});
    live = live && condition;
  }
  Term violation() const {
    Term any = z.bool_val(false);
    for (const auto &failure : failures)
      any = any || failure.condition;
    return assumptions && any;
  }
  std::string cause(const z3::model &model) const {
    for (const auto &failure : failures)
      if (model.eval(failure.condition, true).is_true())
        return failure.reason;
    throw Error("solver", "SAT model did not select a failing obligation");
  }

private:
  z3::context &z;
  const std::map<NodeID, Specification> &callees;
  Term assumptions;
  std::vector<Failure> failures;
  size_t calls = 0;
  size_t budget = 65536;
};

Value concrete(const z3::model &model, const Term &symbol) {
  auto value = model.eval(symbol, true);
  if (value.is_bool())
    return value.is_true();
  return std::bit_cast<int64_t>(value.get_numeral_uint64());
}

SolverResult inconclusive(z3::solver &solver) {
  auto reason = solver.reason_unknown();
  auto status =
      reason.find("timeout") != std::string::npos ? Status::Timeout : Status::Unknown;
  return {status, {{"solver", "unknown"}, {"reason", reason}}};
}
} // namespace

Value solverIdentity(SolverOptions options) {
  if (!options.timeoutMs || options.timeoutMs > 60000 || !options.resourceLimit)
    throw Error("solver", "expected nonzero resource limit and timeout of 1..60000 ms");
  return Object{{"solver", "z3"},
                {"version", Z3_get_full_version()},
                {"logic", "QF_BV"},
                {"timeout_ms", options.timeoutMs},
                {"rlimit", options.resourceLimit},
                {"seed", 0},
                {"semantics", 1},
                {"max_depth", MaxCallDepth}};
}

SolverResult prove(Context &ctx, const Function &fn, const Specification &spec,
                   const std::map<NodeID, Specification> &callees, SolverOptions options) {
  try {
    z3::context z;
    Translation translation(z, callees);
    Terms args;
    for (auto type : fn.sig.parameters)
      args.push_back(translation.variable("arg_" + std::to_string(args.size()), type));
    Term live = z.bool_val(true);
    auto pre = translation.eval(spec.pre, args, nullptr, live);
    live = live && pre;
    auto configure = [&](z3::solver &solver) {
      solver.set("timeout", options.timeoutMs);
      solver.set("rlimit", options.resourceLimit);
      solver.set("random_seed", 0u);
    };
    // Empty domains should not silently discharge arbitrary properties.
    if (spec.pre.op != Op::Boolean || !spec.pre.number) {
      z3::solver domain(z, "QF_BV");
      configure(domain);
      domain.add(live);
      ctx.event("solver_check");
      auto status = domain.check();
      if (status == z3::unknown)
        return inconclusive(domain);
      if (status == z3::unsat)
        return {Status::Unsupported,
                {{"solver", "unsat"}, {"reason", "empty precondition domain"}}};
    }
    auto body = translation.eval(fn.body, args, nullptr, live);
    auto returned = live;
    auto post = translation.eval(spec.post, args, &body, live);
    translation.require(live, post, "postcondition", true);
    z3::solver solver(z, "QF_BV");
    configure(solver);
    solver.add(translation.violation());
    ctx.event("solver_check");
    auto status = solver.check();
    if (status == z3::unknown)
      return inconclusive(solver);
    if (status == z3::unsat)
      return {Status::Proven, {{"solver", "unsat"}}};
    auto model = solver.get_model();
    Array inputs;
    for (const auto &arg : args)
      inputs.push_back(concrete(model, arg));
    Object example{{"args", std::move(inputs)},
                   {"reason", translation.cause(model)},
                   {"abstract", !callees.empty()}};
    if (model.eval(returned, true).is_true())
      example["actual"] = concrete(model, body);
    // Arbitrary results allowed by a weak callee specification need not be
    // reachable in its implementation. Such a model is not a concrete refutation.
    return {callees.empty() ? Status::Disproven : Status::Unknown,
            {{"solver", "sat"}, {"counterexample", std::move(example)}}};
  } catch (const z3::exception &error) {
    return {Status::Unknown, {{"solver", "error"}, {"reason", error.msg()}}};
  }
}
} // namespace graphc::detail
