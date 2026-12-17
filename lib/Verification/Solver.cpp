#include "Solver.h"
#include "../Semantics/Sites.h"
#include "SMTPrinter.h"
#include "Symbolic.h"
#include <chrono>

namespace graphc::detail {
namespace symbolic {
void configure(z3::solver &solver, SolverOptions options) {
  solver.set("timeout", options.timeoutMs);
  solver.set("rlimit", options.resourceLimit);
  solver.set("random_seed", 0u);
}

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

SolverResult inconclusive(z3::solver &solver) {
  auto reason = solver.reason_unknown();
  auto status =
      reason.find("timeout") != std::string::npos ? Status::Timeout : Status::Unknown;
  return {status, {{"solver", "unknown"}, {"reason", reason}}};
}
} // namespace symbolic

using namespace symbolic;
namespace {
// The same symbolic execution builds both the native proof and the portable
// queries. Keep the domain separate so an empty predicate cannot prove a claim.
struct Problem : Inputs {
  bool writer;
  Translation translation;
  Term domain, returned;

  Problem(const Function &fn, const Specification &spec, const Summaries &callees)
      : Inputs(fn.sig), writer(fn.sig.effects.output), translation(*this, callees),
        domain(valid), returned(z.bool_val(false)) {
    if (spec.invariant)
      translation.induct(fn, *spec.invariant);
    auto pre = translation.eval(spec.pre, args, nullptr, domain);
    domain = domain && pre;
  }

  const char *logic() const { return Inputs::logic(translation.usesFloat(), writer); }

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

} // namespace

static Object composition() {
  return {{"version", 2},
          {"max_slots", FormulaSlots},
          {"max_nesting", FormulaDepth},
          {"max_cases", MaxExpressionOperations},
          {"congruences", CongruenceLimit},
          {"index_instances", IndexInstances},
          {"index_slots", IndexSlots}};
}

Value smtIdentity() {
  return Object{{"format", 1},
                {"emitter", "graphc-smtlib2"},
                {"composition", composition()},
                {"version", Z3_get_full_version()},
                {"semantics", SemanticsVersion},
                {"max_input", MaxInputBytes},
                {"max_output", MaxOutputBytes},
                {"induction", 1},
                {"max_loop", MaxProofIterations}};
}

Object renderSMT(const Function &fn, const Specification &spec, const Summaries &callees) {
  try {
    Problem problem(fn, spec, callees);
    problem.evaluate(fn, spec);
    auto logic = problem.logic();
    return Object{{"domain", script(problem.domain, logic)},
                  {"logic", logic},
                  {"violation", script(problem.translation.violation(), logic)}};
  } catch (const z3::exception &error) {
    throw Error("solver", error.msg(), fn.id.str());
  }
}

Value solverIdentity(SolverOptions options) {
  if (!options.timeoutMs || options.timeoutMs > 60000 || !options.resourceLimit)
    throw Error("solver", "expected nonzero resource limit and timeout of 1..60000 ms");
  return Object{{"solver", "z3"},
                {"composition", composition()},
                {"version", Z3_get_full_version()},
                {"logic", "QF_BV"},
                {"input_logic", "QF_AUFBV"},
                {"floating_logic", "QF_BVFP"},
                {"floating_io_logic", "ALL"},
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
                   const Specification &spec, const Summaries &callees,
                   SolverOptions options) {
  try {
    Problem problem(fn, spec, callees);
    auto &z = problem.z;
    auto &args = problem.args;
    auto &input = problem.input;
    auto &translation = problem.translation;
    // Empty domains should not silently discharge arbitrary properties.
    if (spec.pre.op != Op::Boolean || !spec.pre.number) {
      z3::solver domain(z, problem.logic());
      configure(domain, options);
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
      z3::solver solver(z, problem.logic());
      configure(solver, options);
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
      const auto &failure = translation.cause(model);
      auto example = problem.witness(model, fn.sig);
      example["reason"] = failure.reason;
      example["canonical"] = canonical;
      example["abstract"] = abstract;
      if (proofIndex)
        example["proof_index"] = slots::concrete(model, *proofIndex, Type::I64);
      translation.describeCheckpoint(example, failure, model);
      locateWitness(example, *failure.origin, ctx, obligation, fn, spec);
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
