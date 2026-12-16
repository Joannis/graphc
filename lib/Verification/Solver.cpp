#include "Solver.h"
#include "../Semantics/Invariant.h"
#include "../Semantics/Sites.h"
#include "SMTPrinter.h"
#include "Slots.h"
#include "SymbolicOutput.h"
#include <chrono>
#include <limits>
#include <z3++.h>

namespace graphc::detail {
namespace {
using Term = z3::expr;
using Terms = std::vector<Term>;

struct SymbolicInput {
  Term length, bytes;
  explicit SymbolicInput(z3::context &z)
      : length(slots::boundedWord<MaxInputBytes>(z, "input_length")),
        bytes(z.constant("input", z.array_sort(z.bv_sort(64), z.bv_sort(8)))) {}

  Term at(unsigned i) const { return z3::select(bytes, length.ctx().bv_val(i, 64)); }
  uint64_t size(const z3::model &model) const {
    return model.eval(length, true).get_numeral_uint64();
  }
  void describe(Object &witness, const z3::model &model) const {
    const auto n = size(model);
    witness["input_length"] = n;
    if (n > 4096) {
      witness["input_omitted"] = true;
      return;
    }
    std::string data;
    data.reserve(n);
    for (unsigned i = 0; i < n; ++i)
      data.push_back(static_cast<char>(model.eval(at(i), true).get_numeral_uint64()));
    witness["input"] = Input(std::move(data)).value();
  }
};

struct Failure {
  Term condition;
  std::string reason;
  const Expr *origin;
  const char *phase;
};

struct Checkpoint {
  Term count, index, state;
  std::optional<Term> outputLength;
};

class Translation {
public:
  Translation(z3::context &context, const std::map<NodeID, Specification> &callees,
              const SymbolicInput *input)
      : z(context), callees(callees), input(input), assumptions(z.bool_val(true)),
        emitted(z) {}
  Term variable(std::string name, const Type &type) {
    return type == Type::Bool ? z.bool_const(name.c_str())
                              : z.bv_const(name.c_str(), 64 * type.width());
  }

  void induct(const Function &fn, const Expr &predicate) {
    loop = &inductionFold(fn.body);
    invariant = &predicate;
    writer = fn.sig.effects.output;
    phase = "initial";
  }

  // 'live' is the set of executions that reached this expression without
  // an earlier violation. Evaluate strict operands left to right.
  Term eval(const Expr &expr, const Terms &args, const Term *result, Term &live,
            bool record = true) {
    size_t cost = expr.type.width();
    if (expr.op == Op::At || expr.op == Op::Put)
      cost += expr.inputs[0].type.width();
    if (budget < cost)
      throw Error("unsupported", "expanded formula exceeds 65536 slots");
    budget -= cost;
    auto child = [&](size_t index) {
      return eval(expr.inputs.at(index), args, result, live, record);
    };
    switch (expr.op) {
    case Op::Integer:
      return z.bv_val(expr.number, 64);
    case Op::Boolean:
      return z.bool_val(expr.number != 0);
    case Op::Emit: {
      auto value = child(0);
      require(live, z3::ule(value, z.bv_val(255, 64)), "byte_range", record, expr);
      append(live, z.bv_val(1, 64), value.extract(7, 0), expr);
      return value;
    }
    case Op::OutputLength:
      return observed->length;
    case Op::OutputByte: {
      auto index = child(0);
      require(live, z3::ult(index, observed->length), "bounds", record, expr);
      return observed->at(index, budget);
    }
    case Op::InputLength:
    case Op::Byte: {
      if (!input)
        throw Error("unsupported", "input operation in pure formula");
      if (expr.op == Op::InputLength)
        return input->length;
      auto index = child(0);
      require(live, z3::ult(index, input->length), "bounds", record, expr);
      return z3::zext(z3::select(input->bytes, index), 56);
    }
    case Op::Argument:
      return args.at(expr.number);
    case Op::Local:
      return locals.at(locals.size() - 1 - expr.number);
    case Op::Constant:
    case Op::Literal:
    case Op::Record:
    case Op::Array: {
      if (expr.type.scalar())
        return child(0);
      Term words = slots::pack(child(0));
      for (size_t i = 1; i < expr.inputs.size(); ++i)
        words = z3::concat(words, slots::pack(child(i)));
      return words;
    }
    case Op::At:
    case Op::Put: {
      const auto &type = expr.inputs[0].type;
      auto values = child(0);
      auto index = child(1);
      bool put = expr.op == Op::Put;
      auto item = put ? child(2) : slots::part(values, type, 0);
      require(live, z3::ult(index, z.bv_val(static_cast<unsigned>(type.length()), 64)),
              "bounds", record, expr);
      if (!put) {
        for (size_t i = 1; i < type.length(); ++i) {
          auto matches = index == z.bv_val(static_cast<unsigned>(i), 64);
          item = z3::ite(matches, slots::part(values, type, i), item);
        }
        return item;
      }
      auto select = [&](unsigned i) {
        return slots::pack(
            z3::ite(index == z.bv_val(i, 64), item, slots::part(values, type, i)));
      };
      auto words = select(0);
      for (size_t i = 1; i < type.length(); ++i)
        words = z3::concat(words, select(i));
      return words;
    }
    case Op::Length:
      (void)child(0);
      return z.bv_val(expr.number, 64);
    case Op::With: {
      auto original = child(0);
      auto replacement = child(1);
      return slots::change(original, expr.type, expr.number, replacement);
    }
    case Op::Ok:
    case Op::Error:
      return slots::result(expr.type, expr.op == Op::Ok, child(0));
    case Op::IsOk:
      return slots::isOk(child(0));
    case Op::Field:
    case Op::Unwrap:
    case Op::UnwrapError: {
      auto value = child(0);
      if (expr.op != Op::Field) {
        auto ok = slots::isOk(value);
        require(live, expr.number ? !ok : ok, "variant", record, expr);
      }
      return slots::part(value, expr.inputs[0].type, expr.number);
    }
    case Op::Let: {
      auto value = child(0);
      locals.push_back(value);
      auto body = child(1);
      locals.pop_back();
      return body;
    }
    case Op::Fold: {
      if (&expr == loop)
        return induction(expr, args, live);
      if (expr.number > MaxProofIterations)
        throw Error("unsupported", "SMT loop expansion is limited to 64 iterations");
      auto count = child(0);
      require(live, z3::ule(count, z.bv_val(expr.number, 64)), "bounds", record, expr);
      auto state = child(1);
      for (int64_t i = 0; i < expr.number; ++i) {
        auto index = z.bv_val(i, 64);
        auto more = z3::ult(index, count);
        auto active = live && more;
        locals.push_back(index);
        locals.push_back(state);
        auto step = eval(expr.inputs.at(2), args, result, active, record);
        locals.pop_back();
        locals.pop_back();
        live = (live && !more) || active;
        state = z3::ite(more, step, state);
      }
      return state;
    }
    case Op::ProofIndex:
      // One arbitrary word for the entire obligation, including all
      // induction phases. A proved callee holds at this same word.
      if (!arbitrary)
        arbitrary = z.bv_const("proof_index", 64);
      return *arbitrary;
    case Op::Result:
      if (!result)
        throw Error("contract", "unbound result");
      return *result;
    case Op::Assert: {
      auto condition = child(0);
      require(live, condition, "assertion", record, expr);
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
      // Preconditions are call-free. A violation while evaluating the
      // assumed precondition points to this particular application.
      application = &expr;
      auto pre = eval(spec.pre, actuals, nullptr, live);
      application = nullptr;
      require(live, pre, "callee_precondition", true, expr);
      auto suffix = std::to_string(calls++);
      auto fresh = variable("return_" + suffix, expr.type);
      // The callee has already established safety and its postcondition on
      // every input satisfying its precondition. Do not constrain other paths.
      auto defined = slots::valid(fresh, expr.type);
      std::optional<SymbolicOutput> chunk;
      if (spec.output) {
        chunk.emplace(z, suffix);
        defined = defined && z3::ule(chunk->length, chunk->maximum());
        observed = &*chunk;
      }
      auto post = eval(spec.post, actuals, &fresh, defined, false);
      observed = &emitted;
      assumptions = assumptions && z3::implies(live, defined && post);
      // The callee's guarantee holds for a fresh buffer. At this call site
      // we must also prove enough room remains after every preceding write.
      if (chunk)
        append(live, chunk->length, chunk->segments.front().bytes, expr);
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
    case Op::BitAnd:
      return lhs & rhs;
    case Op::BitOr:
      return lhs | rhs;
    case Op::BitXor:
      return lhs ^ rhs;
    case Op::Shl:
      return z3::shl(lhs, rhs & z.bv_val(63, 64));
    case Op::LShr:
      return z3::lshr(lhs, rhs & z.bv_val(63, 64));
    case Op::AShr:
      return z3::ashr(lhs, rhs & z.bv_val(63, 64));
    case Op::Div:
    case Op::Rem: {
      auto nonzero = rhs != z.bv_val(0, 64);
      auto overflow =
          lhs == z.bv_val(std::numeric_limits<int64_t>::min(), 64) && rhs == z.bv_val(-1, 64);
      require(live, nonzero && !overflow, "division", record, expr);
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

  void require(Term &live, const Term &condition, const char *reason, bool record,
               const Expr &origin) {
    if (record)
      failures.push_back(
          {live && !condition, reason, application ? application : &origin, phase});
    live = live && condition;
  }
  void append(Term &live, const Term &count, const Term &bytes, const Expr &origin) {
    require(live, z3::ule(count, emitted.maximum() - emitted.length), "output_limit", true,
            origin);
    emitted.append(live, count, bytes);
  }
  const std::optional<Term> &proofIndex() const { return arbitrary; }
  std::optional<Term> sameIndex() const {
    if (!checkpoint || !arbitrary)
      return {};
    return *arbitrary == checkpoint->index;
  }
  void describeOutput(Object &witness, const z3::model &model) const {
    emitted.describe(witness, model);
  }
  void describeCheckpoint(Object &example, const Failure &failure,
                          const z3::model &model) const {
    if (!failure.phase)
      return;
    example["phase"] = failure.phase;
    if (std::string_view(failure.phase) == "initial")
      return;
    const auto &point = *checkpoint;
    example["count"] = slots::concrete(model, point.count, Type::I64);
    example["index"] = slots::concrete(model, point.index, Type::I64);
    example["state"] = slots::concrete(model, point.state, loop->type);
    if (point.outputLength)
      example["prior_output_length"] = slots::concrete(model, *point.outputLength, Type::I64);
  }
  Term violation() const {
    Term any = z.bool_val(false);
    for (const auto &failure : failures)
      any = any || failure.condition;
    return assumptions && any;
  }
  const Failure &cause(const z3::model &model) const {
    for (const auto &failure : failures)
      if (model.eval(failure.condition, true).is_true())
        return failure;
    throw Error("solver", "SAT model did not select a failing obligation");
  }

private:
  Term induction(const Expr &expr, const Terms &args, Term &live) {
    auto at = [&](const Expr &body, const Term &index, const Term &state, Term &path,
                  bool record = true) {
      locals.push_back(index);
      locals.push_back(state);
      auto value = eval(body, args, nullptr, path, record);
      locals.pop_back();
      locals.pop_back();
      return value;
    };

    // The bound and initial value are executable operations even for zero trips.
    // Every reachable loop entry must satisfy a well-defined invariant.
    auto count = eval(expr.inputs.at(0), args, nullptr, live);
    require(live, z3::ule(count, z.bv_val(expr.number, 64)), "bounds", true, expr);
    auto initial = eval(expr.inputs.at(1), args, nullptr, live);
    auto starts = at(*invariant, z.bv_val(0, 64), initial, live);
    require(live, starts, "invariant_initial", true, *invariant);

    // Check an arbitrary valid checkpoint. Never assert its invariant globally:
    // an inconsistent annotation would then hide initiation failures. The
    // checkpoint only controls reachability of preservation and exit checks.
    auto index = slots::boundedWord<MaxIterations>(z, "loop_index");
    auto state = variable("loop_state", expr.type);
    auto path = live && z3::ule(index, count) && slots::valid(state, expr.type);
    checkpoint.emplace(Checkpoint{count, index, state, {}});
    std::optional<SymbolicOutput> prefix;
    if (writer) {
      prefix.emplace(z, "loop");
      emitted = *prefix;
      checkpoint->outputLength = emitted.length;
      path = path && z3::ule(emitted.length, emitted.maximum());
    }
    auto holds = at(*invariant, index, state, path, false);
    path = path && holds;

    phase = "step";
    auto active = path && z3::ult(index, count);
    auto next = at(expr.inputs.at(2), index, state, active);
    auto preserved = at(*invariant, index + z.bv_val(1, 64), next, active);
    require(active, preserved, "invariant_step", true, *invariant);

    // Exit from the checkpoint at count, without evaluating another step.
    phase = "exit";
    if (prefix)
      emitted = std::move(*prefix);
    live = path && index == count;
    return state;
  }

  z3::context &z;
  const std::map<NodeID, Specification> &callees;
  const SymbolicInput *input;
  Term assumptions;
  SymbolicOutput emitted;
  const SymbolicOutput *observed = &emitted;
  Terms locals;
  std::vector<Failure> failures;
  const Expr *application = nullptr;
  const Expr *loop = nullptr;
  const Expr *invariant = nullptr;
  const char *phase = nullptr;
  bool writer = false;
  std::optional<Checkpoint> checkpoint;
  std::optional<Term> arbitrary;
  size_t calls = 0;
  size_t budget = 65536;
};

// Two builds of the same solver can select different satisfying assignments.
// Only publish a concrete refutation after selecting the lexicographically
// first argument tuple, with false before true and i64 ordered by unsigned bits.
// A caller with abstract returns has no concrete refutation to canonicalize.
bool canonicalize(Context &ctx, z3::solver &solver, const Terms &args, z3::model &model,
                  SolverOptions options) {
  using namespace std::chrono;
  if (args.empty())
    return true;
  auto deadline = steady_clock::now() + milliseconds(options.timeoutMs);
  auto &z = solver.ctx();
  auto bits = [&](const Term &arg) {
    return arg.is_bool() ? z3::ite(arg, z.bv_val(1, 1), z.bv_val(0, 1)) : arg;
  };
  Term tuple = bits(args.front());
  for (size_t i = 1; i < args.size(); ++i)
    tuple = z3::concat(tuple, bits(args[i]));
  auto width = tuple.get_sort().bv_size();
  if (model.eval(tuple == z.bv_val(0, width), true).is_true())
    return true;

  auto probe = [&](Term condition) {
    auto remaining = ceil<milliseconds>(deadline - steady_clock::now()).count();
    if (remaining <= 0)
      return z3::unknown;
    solver.set("timeout", static_cast<unsigned>(remaining));
    ctx.event("solver_check");
    auto status = solver.check(1, &condition);
    if (status == z3::sat)
      model = solver.get_model();
    return status;
  };
  // Common case for exact preconditions. Discharge all bits in one check.
  auto smaller = z3::ult(tuple, model.eval(tuple, true));
  auto status = probe(smaller);
  if (status != z3::sat)
    return status == z3::unsat;
  solver.add(smaller);

  // Maintain a satisfying model for the chosen prefix. A zero in this
  // model needs no probe. A one is permanent only after ruling out zero.
  for (unsigned end = width; end > 0; --end) {
    auto zero = tuple.extract(end - 1, end - 1) == z.bv_val(0, 1);
    if (model.eval(zero, true).is_true()) {
      solver.add(zero);
      continue;
    }
    status = probe(zero);
    if (status == z3::unknown)
      return false;
    solver.add(status == z3::sat ? zero : !zero);
  }
  return true;
}

bool selectWitness(Context &ctx, z3::solver &solver, const Terms &args,
                   const std::optional<SymbolicInput> &input,
                   const std::optional<Term> &proofIndex, z3::model &model,
                   SolverOptions options) {
  // Select the smallest proof index after fixing the concrete case.
  if (!input) {
    if (!proofIndex)
      return canonicalize(ctx, solver, args, model, options);
    auto tuple = args;
    tuple.push_back(*proofIndex);
    return canonicalize(ctx, solver, tuple, model, options);
  }
  // First minimize the byte count, then the ordinary arguments. Lock that
  // prefix before selecting the lexicographically smallest concrete bytes.
  Terms prefix{input->length};
  prefix.insert(prefix.end(), args.begin(), args.end());
  if (!canonicalize(ctx, solver, prefix, model, options))
    return false;
  auto size = input->size(model);
  if (size > 256)
    return false;
  for (const auto &term : prefix)
    solver.add(term == model.eval(term, true));
  Terms bytes;
  for (unsigned i = 0; i < size; ++i)
    bytes.push_back(input->at(i));
  if (proofIndex)
    bytes.push_back(*proofIndex);
  return canonicalize(ctx, solver, bytes, model, options);
}

// The same symbolic execution builds both the native proof and the portable
// queries. Keep the domain separate so an empty predicate cannot prove a claim.
struct Problem {
  z3::context z;
  std::optional<SymbolicInput> input;
  const char *logic;
  Translation translation;
  Terms args;
  Term domain, returned;

  Problem(const Function &fn, const Specification &spec,
          const std::map<NodeID, Specification> &callees)
      : input(fn.sig.effects.input ? std::optional<SymbolicInput>{std::in_place, z}
                                   : std::nullopt),
        logic(input || fn.sig.effects.output ? "QF_AUFBV" : "QF_BV"),
        translation(z, callees, input ? &*input : nullptr), domain(z.bool_val(true)),
        returned(z.bool_val(false)) {
    if (input)
      domain = z3::ule(input->length, z.bv_val(static_cast<unsigned>(MaxInputBytes), 64));
    for (const auto &type : fn.sig.parameters) {
      args.push_back(translation.variable("arg_" + std::to_string(args.size()), type));
      if (!type.scalar())
        domain = domain && slots::valid(args.back(), type);
    }
    if (spec.invariant)
      translation.induct(fn, *spec.invariant);
    auto pre = translation.eval(spec.pre, args, nullptr, domain);
    domain = domain && pre;
  }

  Term evaluate(const Function &fn, const Specification &spec) {
    auto live = domain;
    auto body = translation.eval(fn.body, args, nullptr, live);
    returned = live;
    auto post = translation.eval(spec.post, args, &body, live);
    translation.require(live, post, "postcondition", true, spec.post);
    return body;
  }
};

void locateWitness(Object &example, const Expr &origin, Context &ctx, NodeID obligation,
                   const Function &fn, const Specification &spec) {
  if (auto site = expressionSite(fn.body, origin)) {
    example["node"] = fn.id.str();
    example["location"] =
        describeLocation(sourceLocation("body", ctx.read(fn.id).payload.at("body"), site));
    return;
  }
  if (spec.invariant) {
    if (auto site = expressionSite(*spec.invariant, origin)) {
      example["node"] = obligation.str();
      example["location"] = describeLocation(
          sourceLocation("invariant", ctx.read(obligation).payload.at("invariant"), site));
      return;
    }
  }
  auto site = expressionSite(spec.pre, origin);
  auto field = site ? "requires" : "ensures";
  if (!site)
    site = expressionSite(spec.post, origin);
  auto claim = ctx.read(obligation);
  example["node"] = obligation.str();
  example["location"] = describeLocation(sourceLocation(
      std::string("contract.") + field, claim.payload.at("contract").at(field), site));
}

SolverResult inconclusive(z3::solver &solver) {
  auto reason = solver.reason_unknown();
  auto status =
      reason.find("timeout") != std::string::npos ? Status::Timeout : Status::Unknown;
  return {status, {{"solver", "unknown"}, {"reason", reason}}};
}
} // namespace

Value smtIdentity() {
  return Object{{"format", 1},
                {"emitter", "graphc-smtlib2"},
                {"version", Z3_get_full_version()},
                {"semantics", SemanticsVersion},
                {"max_input", MaxInputBytes},
                {"max_output", MaxOutputBytes},
                {"induction", 1},
                {"max_loop", MaxProofIterations}};
}

Object renderSMT(const Function &fn, const Specification &spec,
                 const std::map<NodeID, Specification> &callees) {
  try {
    Problem problem(fn, spec, callees);
    auto domain = script(problem.domain, problem.logic);
    problem.evaluate(fn, spec);
    return Object{{"domain", std::move(domain)},
                  {"logic", problem.logic},
                  {"violation", script(problem.translation.violation(), problem.logic)}};
  } catch (const z3::exception &error) {
    throw Error("solver", error.msg(), fn.id.str());
  }
}

Value solverIdentity(SolverOptions options) {
  if (!options.timeoutMs || options.timeoutMs > 60000 || !options.resourceLimit)
    throw Error("solver", "expected nonzero resource limit and timeout of 1..60000 ms");
  return Object{{"solver", "z3"},
                {"version", Z3_get_full_version()},
                {"logic", "QF_BV"},
                {"input_logic", "QF_AUFBV"},
                {"max_input", MaxInputBytes},
                {"max_output", MaxOutputBytes},
                {"timeout_ms", options.timeoutMs},
                {"rlimit", options.resourceLimit},
                {"seed", 0},
                {"witness_order", "unsigned-lex-v2"},
                {"semantics", SemanticsVersion},
                {"induction", 1},
                {"max_loop", MaxProofIterations},
                {"max_depth", MaxCallDepth}};
}

SolverResult prove(Context &ctx, NodeID obligation, const Function &fn,
                   const Specification &spec, const std::map<NodeID, Specification> &callees,
                   SolverOptions options) {
  try {
    Problem problem(fn, spec, callees);
    auto &z = problem.z;
    auto &args = problem.args;
    auto &input = problem.input;
    auto &translation = problem.translation;
    auto configure = [&](z3::solver &solver) {
      solver.set("timeout", options.timeoutMs);
      solver.set("rlimit", options.resourceLimit);
      solver.set("random_seed", 0u);
    };
    // Empty domains should not silently discharge arbitrary properties.
    if (spec.pre.op != Op::Boolean || !spec.pre.number) {
      z3::solver domain(z, problem.logic);
      configure(domain);
      domain.add(problem.domain);
      ctx.event("solver_check");
      auto status = domain.check();
      if (status == z3::unknown)
        return inconclusive(domain);
      if (status == z3::unsat)
        return {Status::Unsupported,
                {{"solver", "unsat"}, {"reason", "empty precondition domain"}}};
    }
    auto body = problem.evaluate(fn, spec);
    const auto violation = translation.violation();
    auto check = [&](const std::optional<Term> &partition) -> SolverResult {
      z3::solver solver(z, problem.logic);
      configure(solver);
      if (partition)
        solver.add(*partition);
      solver.add(violation);
      ctx.event("solver_check");
      auto status = solver.check();
      if (status == z3::unknown)
        return inconclusive(solver);
      if (status == z3::unsat)
        return {Status::Proven, {{"solver", "unsat"}}};
      auto model = solver.get_model();
      bool abstract = !callees.empty() || spec.invariant.has_value();
      auto &proofIndex = translation.proofIndex();
      bool canonical =
          !abstract && selectWitness(ctx, solver, args, input, proofIndex, model, options);
      // SAT already supplied a valid witness. Exhausting the additional
      // selection budget must not put an arbitrary choice in the shared cache.
      if (!canonical)
        ctx.nonReusable();
      Array inputs;
      for (size_t i = 0; i < args.size(); ++i)
        inputs.push_back(slots::concrete(model, args[i], fn.sig.parameters[i]));
      const auto &failure = translation.cause(model);
      Object example{{"args", std::move(inputs)},
                     {"reason", failure.reason},
                     {"canonical", canonical},
                     {"abstract", abstract}};
      if (proofIndex)
        example["proof_index"] = slots::concrete(model, *proofIndex, Type::I64);
      translation.describeCheckpoint(example, failure, model);
      locateWitness(example, *failure.origin, ctx, obligation, fn, spec);
      if (input)
        input->describe(example, model);
      if (model.eval(problem.returned, true).is_true()) {
        example["actual"] = slots::concrete(model, body, fn.sig.result);
        if (fn.sig.effects.output)
          translation.describeOutput(example, model);
      }
      // Returns and checkpoints allowed by a weak specification need not be
      // reachable in the implementation.
      return {abstract ? Status::Unknown : Status::Disproven,
              {{"solver", "sat"}, {"counterexample", std::move(example)}}};
    };
    // A group appended in this step and the groups already in the prefix
    // have different justifications. Split the proof into complementary
    // cases so equality can simplify the input/output array indices first.
    // The exported script checks their union in one query.
    auto same = translation.sameIndex();
    if (!same)
      return check({});
    auto current = check(same);
    if (current.status != Status::Proven)
      return current;
    return check(!*same);
  } catch (const z3::exception &error) {
    return {Status::Unknown, {{"solver", "error"}, {"reason", error.msg()}}};
  }
}
} // namespace graphc::detail
