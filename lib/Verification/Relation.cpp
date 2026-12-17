#include "Relation.h"
#include "../Semantics/Sites.h"
#include "Symbolic.h"
#include <set>

namespace graphc::detail {
namespace {
using namespace symbolic;

// Restrict both walks to this pair of roots. A checker can also retain
// closures from earlier comparisons, which must not influence the answer.
SharedCalls commonCalls(z3::context &z, const Program &left, NodeID before,
                        const Program &right, NodeID after) {
  std::set<NodeID> reachable, visited;
  auto visit = [&](auto &self, NodeID id) -> void {
    if (reachable.insert(id).second)
      for (const auto &[child, sig] : left.functions.at(id).callees)
        self(self, child);
  };
  visit(visit, before);
  SharedCalls result;
  auto match = [&](auto &self, NodeID id) -> void {
    if (!visited.insert(id).second || result.size() >= MaxSharedCalls)
      return;
    const auto &fn = right.functions.at(id);
    if (!fn.sig.effects.output && reachable.contains(id) &&
        left.closures.at(id).digest == right.closures.at(id).digest) {
      // The immutable byte input is fixed across this pair of executions.
      // No previous output or stack state can affect a call at a safe depth.
      z3::sort_vector args(z);
      for (const auto &type : fn.sig.parameters)
        args.push_back(valueSort(z, type));
      result.emplace(id,
                     SharedCall{z.function(("guard_" + id.str()).c_str(), args, z.bv_sort(8)),
                                z.function(("result_" + id.str()).c_str(), args,
                                           valueSort(z, fn.sig.result))});
      return;
    }
    for (const auto &[child, sig] : fn.callees)
      self(self, child);
  };
  match(match, after);
  return result;
}

struct Evaluation {
  const Program &program;
  const Signature &signature;
  Translation translation;
  Term returned, value;

  Evaluation(Inputs &frame, const Program &program, const Function &root, const Term &domain,
             std::string prefix, const SharedCalls *shared)
      : program(program), signature(root.sig),
        translation(frame, program.summaries, &program.functions, std::move(prefix), shared),
        returned(domain), value(translation.apply(root.id, root.body, frame.args, returned)) {
  }

  Object describe(const z3::model &model) const {
    Object observation;
    if (model.eval(returned, true).is_true()) {
      observation["result"] = slots::concrete(model, value, signature.result);
      if (signature.effects.output)
        translation.describeOutput(observation, model);
    } else {
      const auto &failure = translation.cause(model);
      observation["guard"] = failure.reason;
      for (const auto &[id, fn] : program.functions) {
        if (auto site = expressionSite(fn.body, *failure.origin)) {
          observation["node"] = id.str();
          observation["site"] = site;
          break;
        }
      }
    }
    return observation;
  }
};

struct Comparison {
  Context &ctx;
  const Program &left;
  const Function &first;
  const Program &right;
  const Function &second;
  SolverOptions options;
  Inputs frame{first.sig};
  Term domain{frame.valid};
  bool floating = false;

  SolverResult solve(const Expr &pre);
  SolverResult search(const SharedCalls *shared);
};

SolverResult Comparison::solve(const Expr &pre) {
  const auto &sig = first.sig;
  auto &z = frame.z;
  if (pre.op != Op::Boolean || !pre.number) {
    // Precondition guards are obligations in their own right. Silently
    // dropping the inputs where a predicate fails can hide a counterexample.
    Summaries none;
    Translation predicate(frame, none);
    auto condition = predicate.eval(pre, frame.args, nullptr, domain);
    floating = predicate.usesFloat();
    auto logic = frame.logic(floating, false);
    if (!z3::eq(domain, frame.valid)) {
      z3::solver defined(z, logic);
      configure(defined, options);
      defined.add(frame.valid && predicate.constraints() && !domain);
      ctx.event("solver_check");
      auto check = defined.check();
      if (check == z3::unknown)
        return inconclusive(defined);
      if (check == z3::sat) {
        auto model = defined.get_model();
        auto example = frame.witness(model, sig);
        example["guard"] = predicate.cause(model).reason;
        return {
            Status::Unsupported,
            {{"reason", "undefined precondition"}, {"invalid_input", std::move(example)}}};
      }
    }
    domain = domain && condition && predicate.constraints();
    z3::solver nonempty(z, logic);
    configure(nonempty, options);
    nonempty.add(domain);
    ctx.event("solver_check");
    auto check = nonempty.check();
    if (check == z3::unknown)
      return inconclusive(nonempty);
    if (check == z3::unsat)
      return {Status::Unsupported, {{"reason", "empty precondition domain"}}};
  }

  try {
    return search(nullptr);
  } catch (const Error &error) {
    if (error.code != "unsupported" || !left.summaries.empty() || !right.summaries.empty())
      throw;
    // If expansion hit a limit, try a stronger statement that is independent
    // of what the unchanged helpers compute and whether they succeed.
    auto shared = commonCalls(z, left, first.id, right, second.id);
    if (shared.empty())
      throw;
    auto result = search(&shared);
    Array ids;
    for (const auto &[id, call] : shared)
      ids.emplace_back(id.str());
    result.details.emplace("mode", "shared_calls");
    result.details.emplace("callees", std::move(ids));
    return result;
  }
}

SolverResult Comparison::search(const SharedCalls *shared) {
  const auto &sig = first.sig;
  auto &z = frame.z;
  Evaluation a(frame, left, first, domain, "left_", shared);
  Evaluation b(frame, right, second, domain, "right_", shared);
  auto &x = a.translation, &y = b.translation;
  auto missing = x.uncovered() || y.uncovered();
  auto failure = (a.returned != b.returned) || (x.failureCode() != y.failureCode());
  auto different = a.value != b.value;
  std::optional<Term> index, leftByte, rightByte;
  if (sig.effects.output) {
    // An arbitrary position witnesses disagreement even in a symbolic slice.
    // The same word is available to every proved indexed postcondition.
    index = z.bv_const("proof_index", 64);
    leftByte = x.outputAt(*index);
    rightByte = y.outputAt(*index);
    different = different || (x.outputLength() != y.outputLength()) ||
                (z3::ult(*index, x.outputLength()) && *leftByte != *rightByte);
  }
  // The worker never publishes a return or partial bytes after a guard.
  // Missing coverage is a proof obligation even if both sides miss it.
  auto mismatch = missing || failure || (a.returned && b.returned && different);
  auto logic =
      shared ? "ALL"
             : frame.logic(floating || x.usesFloat() || y.usesFloat(), sig.effects.output);
  z3::solver solver(z, logic);
  configure(solver, options);
  solver.add(domain && x.constraints() && y.constraints() && mismatch);
  ctx.event("solver_check");
  auto status = solver.check();
  if (status == z3::unknown)
    return inconclusive(solver);
  if (status == z3::unsat)
    return {Status::Proven, {{"solver", "unsat"}}};
  if (shared)
    return {
        Status::Unknown,
        {{"solver", "sat"}, {"reason", "difference depends on abstract callee behavior"}}};

  auto model = solver.get_model();
  bool abstract = !left.summaries.empty() || !right.summaries.empty();
  bool canonical = !abstract && selectWitness(ctx, solver, frame, index, model, options);
  if (!canonical)
    ctx.nonReusable();
  auto example = frame.witness(model, sig);
  example["canonical"] = canonical;
  example["abstract"] = abstract;
  example["left"] = a.describe(model);
  example["right"] = b.describe(model);
  if (model.eval(missing, true).is_true())
    example["reason"] = "callee_precondition";
  else if (model.eval(failure, true).is_true())
    example["reason"] = "guard";
  else if (model.eval(a.value != b.value, true).is_true())
    example["reason"] = "result";
  else if (model.eval(x.outputLength() != y.outputLength(), true).is_true())
    example["reason"] = "output_length";
  else if (index && model.eval(*leftByte != *rightByte, true).is_true()) {
    example["reason"] = "output_byte";
    example["offset"] = model.eval(*index, true).get_numeral_uint64();
    example["left_byte"] = model.eval(*leftByte, true).get_numeral_uint64();
    example["right_byte"] = model.eval(*rightByte, true).get_numeral_uint64();
  } else
    throw Error("solver", "SAT model did not select a difference");
  return {abstract ? Status::Unknown : Status::Disproven,
          {{"solver", "sat"}, {"counterexample", std::move(example)}}};
}
} // namespace

SolverResult comparePrograms(Context &ctx, const Program &left, NodeID before,
                             const Program &right, NodeID after, const Expr &precondition,
                             SolverOptions options) {
  try {
    Comparison comparison{
        ctx, left, left.functions.at(before), right, right.functions.at(after), options};
    return comparison.solve(precondition);
  } catch (const Error &error) {
    if (error.code != "unsupported")
      throw;
    return {Status::Unsupported, {{"reason", error.what()}}};
  } catch (const z3::exception &error) {
    return {Status::Unknown, {{"solver", "error"}, {"reason", error.msg()}}};
  }
}
} // namespace graphc::detail
