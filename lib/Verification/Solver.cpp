#include "Solver.h"
#include "../Semantics/Sites.h"
#include "SMTPrinter.h"
#include "Symbolic.h"
#include <chrono>
#include <iostream>
#include <sstream>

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

  Term evaluate(const Function &fn, const Specification &spec) {
    auto live = domain;
    auto body = translation.execute(fn, live);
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
    problem.evaluate(fn, spec);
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
                {"floating_io_logic", "ALL"},
                {"max_input", MaxInputBytes},
                {"max_output", MaxOutputBytes},
                {"max_memory", MaxMemoryBytes},
                {"timeout_ms", options.timeoutMs},
                {"rlimit", options.resourceLimit},
                {"seed", 0},
                {"witness_order", "unsigned-lex-v3"},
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
    // Temporary diagnostics for the public std.math max_index fixture only.
    // These measurements do not affect the proof verdict or its evidence.
    const bool trace = obligation &&
                       obligation->str() == "1a971f29-3311-8794-9dd9-090d937e531e";
    auto report = [&](const char *label, z3::solver &solver,
                      z3::check_result status, unsigned limit,
                      std::chrono::steady_clock::time_point started) {
      if (!trace)
        return;
      std::ostringstream line;
      line << "math.max_index solver-diagnostic " << label
           << " status=" << status << " limit=" << limit
           << " elapsed_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - started).count();
      if (status == z3::unknown)
        line << " reason=" << solver.reason_unknown();
      auto stats = solver.statistics();
      for (unsigned i = 0; i < stats.size(); ++i)
        if (stats.key(i) == "rlimit count" && stats.is_uint(i))
          line << " context_rlimit_count=" << stats.uint_value(i);
      line << '\n';
      std::cerr << line.str();
    };
    // Empty domains should not silently discharge arbitrary properties.
    if (spec.pre.op != Op::Boolean || !spec.pre.number) {
      z3::solver domain(z, problem.logic());
      configure(domain, options);
      domain.add(problem.domain);
      ctx.event("solver_check");
      auto started = std::chrono::steady_clock::now();
      auto status = domain.check();
      report("domain", domain, status, options.resourceLimit, started);
      if (status == z3::unknown)
        return inconclusive(domain);
      if (status == z3::unsat)
        return {Status::Unsupported,
                {{"solver", "unsat"}, {"reason", "empty precondition domain"}}};
    }
    auto body = problem.evaluate(fn, spec);
    const auto violation = translation.violation();
    auto check = [&](const std::optional<Term> &partition, const char *label) -> SolverResult {
      z3::solver solver(z, problem.logic());
      configure(solver, options);
      // Let Z3 normalize associative, commutative bit-vector terms before
      // bit-blasting. Target-specific reductions may reorder integer lanes.
      if (problem.logic() == SortedViolationLogic)
        solver.set("bv_sort_ac", true);
      if (partition)
        solver.add(*partition);
      solver.add(violation);
      ctx.event("solver_check");
      auto started = std::chrono::steady_clock::now();
      auto status = solver.check();
      report(label, solver, status, options.resourceLimit, started);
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
      return check({}, "whole");
    auto split = [&](const Term &guard, const char *positive, const char *negative) {
      auto current = check(guard, positive);
      if (current.status != Status::Proven)
        return current;
      return check(!guard, negative);
    };
    auto result = split(*same, "same-index", "different-index");
    // If the solver exhausted its resources, try one different partition
    // of the original formula. Never retry a satisfiable abstract checkpoint
    // or combine cases from different partitions to claim coverage.
    if (result.status == Status::Unknown && result.details.at("solver") == "unknown" &&
        translation.indexChoice())
      result = split(*translation.indexChoice(), "choice", "not-choice");
    // Run extra bounded probes only after the actual verdict is final.
    // They never supply proof evidence or alter acceptance. The comparison
    // distinguishes solver search/resource behavior from a changed formula.
    if (trace && result.status == Status::Unknown &&
        result.details.at("solver") == "unknown") {
      try {
        auto probe = [&](const char *label, const Term &guard, const Term &formula,
                         unsigned budget) {
          z3::solver solver(z, problem.logic());
          configure(solver, {options.timeoutMs, budget});
          solver.add(guard);
          solver.add(formula);
          auto started = std::chrono::steady_clock::now();
          auto status = solver.check();
          report(label, solver, status, budget, started);
        };
        probe("repeat-same", *same, violation, options.resourceLimit);
        probe("repeat-different", !*same, violation, options.resourceLimit);
        probe("simplified-same", *same, violation.simplify(), options.resourceLimit);
        probe("simplified-different", !*same, violation.simplify(), options.resourceLimit);
        if (options.resourceLimit == 5'000'000) {
          probe("comparison-same", *same, violation, 10'000'000);
          probe("comparison-different", !*same, violation, 10'000'000);
        }
      } catch (const z3::exception &) {
        std::cerr << "math.max_index solver-diagnostic comparison unavailable\n";
      }
    }
    return result;
  } catch (const z3::exception &error) {
    return {Status::Unknown, {{"solver", "error"}, {"reason", error.msg()}}};
  }
}
} // namespace graphc::detail
