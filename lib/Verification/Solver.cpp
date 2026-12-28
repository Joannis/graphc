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

  // Keep a satisfying model for the chosen prefix. Try a whole zero byte
  // first so small witnesses do not need a separate check for each high
  // bit. An impossible zero byte says nothing about which bit must be one.
  auto chooseZero = [&](unsigned end, unsigned size) {
    auto zero = tuple.extract(end - 1, end - size) == z.bv_val(0, size);
    auto result = model.eval(zero, true).is_true() ? z3::sat : probe(zero);
    if (result == z3::sat)
      solver.add(zero);
    else if (result == z3::unsat && size == 1)
      solver.add(!zero);
    return result;
  };
  for (unsigned end = width; end > 0;) {
    unsigned size = end < 8 ? end : 8;
    status = chooseZero(end, size);
    if (status == z3::unknown)
      return false;
    if (status == z3::unsat && size > 1)
      for (unsigned i = 0; i < size; ++i)
        if (chooseZero(end - i, 1) == z3::unknown)
          return false;
    end -= size;
  }
  return true;
}

bool selectWitness(Context &ctx, z3::solver &solver, const Inputs &frame,
                   const std::optional<Term> &proofIndex, z3::model &model,
                   SolverOptions options) {
  const auto &args = frame.args;
  const auto &input = frame.input;
  // Select the smallest proof index after fixing the concrete case.
  if (!input && frame.collections.empty() && !frame.memoryBytes) {
    if (!proofIndex)
      return canonicalize(ctx, solver, args, model, options);
    auto tuple = args;
    tuple.push_back(*proofIndex);
    return canonicalize(ctx, solver, tuple, model, options);
  }
  // Minimize the arena budget (when modeled), input length, then arguments
  // including sequence lengths. Lock this prefix before choosing contents.
  Terms prefix;
  if (frame.memoryBytes)
    prefix.push_back(*frame.memoryBytes);
  if (input)
    prefix.push_back(input->length);
  prefix.insert(prefix.end(), args.begin(), args.end());
  if (!canonicalize(ctx, solver, prefix, model, options))
    return false;
  auto size = input ? input->size(model) : 0;
  if (size > 256)
    return false;
  for (const auto &term : prefix)
    solver.add(term == model.eval(term, true));
  Terms bytes;
  bool completeTables = false;
  for (unsigned i = 0; i < size; ++i)
    bytes.push_back(input->at(i));
  for (const auto &[index, collection] : frame.collections) {
    auto count = model.eval(collection.length, true).get_numeral_uint64();
    if (count > (256 - size) / collection.type.element().width())
      return false;
    size += count * collection.type.element().width();
    for (unsigned i = 0; i < count; ++i) {
      auto index = collection.length.ctx().bv_val(i, 64);
      if (collection.positions) {
        completeTables = true;
        solver.add(collection.inverse(index));
      }
      bytes.push_back(collection.at(index));
    }
  }
  // All unobserved table rows now need real, distinct keys as well. Solve
  // before canonicalizing so the candidate model satisfies these facts.
  if (completeTables) {
    ctx.event("solver_check");
    auto status = solver.check();
    if (status == z3::unknown)
      return false;
    if (status == z3::unsat)
      throw Error("unsupported", "cannot reconstruct the table witness");
    model = solver.get_model();
  }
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
      : Inputs(fn.sig, needsFreshArena(fn, spec)), writer(fn.sig.effects.output),
        translation(*this, callees), domain(valid), returned(z.bool_val(false)) {
    if (spec.invariant)
      translation.induct(fn, *spec.invariant);
    auto pre = translation.eval(spec.pre, args, nullptr, domain);
    domain = domain && pre && translation.constraints();
  }

  const char *logic() const { return Inputs::logic(translation.usesFloat(), writer); }

  Term evaluate(const Function &fn, const Specification &spec, bool projectPost) {
    auto live = domain;
    auto body = translation.execute(fn, live);
    returned = live;
    auto post = translation.eval(spec.post, args, &body, live);
    // Distribute a postcondition over a bounded result decision tree. This
    // projects unused floating-point fields before bit-blasting. Every branch
    // keeps its original condition; failure and lifetime guards are untouched.
    if (projectPost && translation.usesFloat() && body.is_ite() && body.is_bv()) {
      unsigned leaves = 16;
      z3::expr_vector from(z);
      from.push_back(body);
      auto project = [&](auto &&self, const Term &value, unsigned depth) -> Term {
        if (depth && leaves && value.is_ite()) {
          --leaves;
          auto yes = self(self, value.arg(1), depth - 1);
          auto no = self(self, value.arg(2), depth - 1);
          auto guard = value.arg(0);
          // On the true edge of (ite(p, tag, other) == wanted), distinct
          // literal tags imply !p. Fold that fact only in the projected
          // postcondition on this edge, preserving the original guard.
          if (guard.is_eq() && guard.arg(0).is_ite() && guard.arg(0).is_bv() &&
              guard.arg(0).arg(1).is_numeral() && guard.arg(1).is_numeral() &&
              !z3::eq(guard.arg(0).arg(1), guard.arg(1))) {
            z3::expr_vector predicate(z), replacement(z);
            predicate.push_back(guard.arg(0).arg(0).simplify());
            replacement.push_back(z.bool_val(false));
            yes = yes.substitute(predicate, replacement).simplify();
          }
          return z3::eq(yes, no) ? yes : z3::ite(guard, yes, no);
        }
        z3::expr_vector to(z);
        to.push_back(value);
        return post.substitute(from, to).simplify();
      };
      post = project(project, body, 8);
    }
    translation.require(live, post, "postcondition", true, spec.post);
    return body;
  }
};

void locateWitness(Object &example, const Expr &origin, Context &ctx, NodeID obligation,
                   const Function &fn, const Specification &spec) {
  if (auto site = expressionSite(fn.body, origin)) {
    example["node"] = fn.id.str();
    // The logical call in a projection belongs to this contract. There is
    // no corresponding expression in the implementation's source body.
    if (fn.id == obligation) {
      example["location"] =
          Object{{"field", "projection"}, {"path", ""}, {"operation", "call"}};
      return;
    }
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
                {"floating_bounds", 1},
                {"composition", composition()},
                {"version", Z3_get_full_version()},
                {"semantics", SemanticsVersion},
                {"max_input", MaxInputBytes},
                {"max_output", MaxOutputBytes},
                {"max_memory", MaxMemoryBytes},
                {"induction", 1},
                {"max_loop", MaxProofIterations}};
}

Object renderSMT(const Function &fn, const Specification &spec, const Summaries &callees) {
  try {
    Problem problem(fn, spec, callees);
    // The portable printer accepts the translation's operations. Z3 simplification
    // during projection can produce operators outside that portable subset.
    problem.evaluate(fn, spec, false);
    auto logic = problem.logic();
    return Object{{"domain", script(problem.domain, logic)},
                  {"fresh_arena", problem.memoryBytes.has_value()},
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
                {"floating_bounds", 1},
                {"floating_post_projection", 1},
                {"floating_io_logic", "ALL"},
                {"max_input", MaxInputBytes},
                {"max_output", MaxOutputBytes},
                {"max_memory", MaxMemoryBytes},
                {"timeout_ms", options.timeoutMs},
                {"rlimit", options.resourceLimit},
                {"seed", 0},
                {"witness_order", "unsigned-lex-v3"},
                {"partition_retry", "simplify-once-v1"},
                {"semantics", SemanticsVersion},
                {"induction", 1},
                {"max_loop", MaxProofIterations},
                {"max_depth", MaxCallDepth}};
}

SolverResult prove(Context &ctx, std::optional<NodeID> obligation, const Function &fn,
                   const Specification &spec, const Summaries &callees,
                   SolverOptions options) {
  try {
    Problem problem(fn, spec, callees);
    auto &z = problem.z;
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
    auto body = problem.evaluate(fn, spec, true);
    const auto violation = translation.violation();
    bool retriedPartition = false;
    auto check = [&](const std::optional<Term> &partition) -> SolverResult {
      auto prepare = [&](bool simplify) {
        z3::solver solver(z, problem.logic());
        configure(solver, options);
        // Let Z3 normalize associative, commutative bit-vector terms before
        // bit-blasting. Target-specific reductions may reorder integer lanes.
        if (problem.logic() == SortedViolationLogic)
          solver.set("bv_sort_ac", true);
        if (partition)
          solver.add(*partition);
        solver.add(simplify ? violation.simplify() : violation);
        return solver;
      };
      auto solver = prepare(false);
      ctx.event("solver_check");
      auto status = solver.check();
      // Solver search can exhaust its resources on the original syntax even
      // when the equivalent simplified formula is tractable. Retry at most
      // one inconclusive partition per proof, under the same solver limits.
      // Both complementary cases must still be UNSAT; never retry SAT or
      // claim coverage from an inconclusive check.
      if (status == z3::unknown && partition && !retriedPartition &&
          inconclusive(solver).status == Status::Unknown) {
        retriedPartition = true;
        solver = prepare(true);
        ctx.event("solver_check");
        status = solver.check();
      }
      if (status == z3::unknown)
        return inconclusive(solver);
      if (status == z3::unsat)
        return {Status::Proven, {{"solver", "unsat"}}};
      if (!obligation)
        return {Status::Unknown, {{"solver", "sat"}}};
      auto model = solver.get_model();
      bool abstract = !callees.empty() || spec.invariant.has_value();
      auto &proofIndex = translation.proofIndex();
      bool canonical =
          !abstract && selectWitness(ctx, solver, problem, proofIndex, model, options);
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
      locateWitness(example, *failure.origin, ctx, *obligation, fn, spec);
      if (model.eval(problem.returned, true).is_true()) {
        example["actual"] = translation.concreteResult(model, body, fn.sig.result);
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
    auto split = [&](const Term &guard) {
      auto current = check(guard);
      if (current.status != Status::Proven)
        return current;
      return check(!guard);
    };
    auto result = split(*same);
    // If the solver exhausted its resources, try one different partition
    // of the original formula. Never retry a satisfiable abstract checkpoint
    // or combine cases from different partitions to claim coverage.
    if (result.status == Status::Unknown && result.details.at("solver") == "unknown" &&
        translation.indexChoice())
      return split(*translation.indexChoice());
    return result;
  } catch (const z3::exception &error) {
    return {Status::Unknown, {{"solver", "error"}, {"reason", error.msg()}}};
  }
}
} // namespace graphc::detail
