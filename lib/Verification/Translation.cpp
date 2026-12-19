#include "Analysis.h"
#include "ClosedProgram.h"
#include "LLVMExecution.h"
#include "graphc/Lowering/GuardCodes.h"
#include <unordered_set>

namespace graphc::detail {
namespace {
using namespace symbolic;

// Congruence alone often suffices for wide division. Replacing *both*
// sides with the same arbitrary function of the operands (per opcode and
// width) overapproximates the disagreement formula. Only unsatisfiability
// can be reused. A possible counterexample always needs the concrete query.
std::optional<Term> abstractDivision(Term query) {
  auto &z = query.ctx();
  z3::expr_vector from(z), to(z);
  std::unordered_set<unsigned> seen;
  Terms work{query};
  while (!work.empty()) {
    auto term = work.back();
    work.pop_back();
    if (!term.is_app() || !seen.insert(term.id()).second)
      continue;
    auto op = term.decl().decl_kind();
    if (op == Z3_OP_BSDIV || op == Z3_OP_BUDIV || op == Z3_OP_BSREM || op == Z3_OP_BUREM) {
      auto sort = term.get_sort();
      auto name = "division_" + std::to_string(op) + "_" + std::to_string(sort.bv_size());
      auto abstract = z.function(name.c_str(), sort, sort, sort);
      from.push_back(term);
      to.push_back(abstract(term.arg(0), term.arg(1)));
    }
    if (op == Z3_OP_FPA_DIV &&
        term.arg(0).decl().decl_kind() == Z3_OP_FPA_RM_NEAREST_TIES_TO_EVEN) {
      auto sort = term.get_sort();
      auto name = "ieee_division_rne_" + std::to_string(sort.fpa_sbits());
      auto abstract = z.function(name.c_str(), sort, sort, sort);
      from.push_back(term);
      to.push_back(abstract(term.arg(1), term.arg(2)));
    }
    for (unsigned i = 0; i < term.num_args(); ++i)
      work.push_back(term.arg(i));
  }
  if (from.empty())
    return std::nullopt;
  return query.substitute(from, to);
}

// Compare the independently interpreted ABI outcome with the semantics of
// the typed call graph. No runner output or candidate contract is assumed.
std::string validate(Context &ctx, NodeID id, const Value &request, const Target &target,
                     SolverOptions options) {
  const auto args = request.isNull() ? Value(Object{}) : request;
  for (auto &[key, value] : args.object())
    if (key != "candidate" && key != "requires")
      throw Error("field", "unexpected translation option: " + key);
  auto candidate = args.find("candidate") ? NodeID::parse(args.at("candidate").string()) : id;
  Object report{{"format", "graphc.translation/1"},
                {"candidate", candidate.str()},
                {"target", target.identity()},
                {"stage", "llvm_ir"},
                {"machine_code_checked", false}};
  auto answer = [&](std::string status, std::string reason = "") {
    report["status"] = status;
    if (!reason.empty())
      report["reason"] = std::move(reason);
    if (status == "unknown")
      ctx.nonReusable();
    return encode(report);
  };
  try {
    auto left = closedProgram(ctx, id);
    auto right = candidate == id ? std::optional<Program>{}
                                 : std::optional{closedProgram(ctx, candidate)};
    auto &source = left.functions.at(id);
    auto &sig = source.sig;
    auto &translated = right ? *right : left;
    if (translated.functions.at(candidate).sig != sig)
      return answer("incompatible", "different signatures");
    report["graph"] = left.closures.at(id).digest.hex();
    report["implementation"] = translated.closures.at(candidate).digest.hex();
    auto pre = checkPredicate(args.find("requires") ? args.at("requires") : Value(true), sig,
                              false, "requires");
    Inputs frame(sig);
    auto &z = frame.z;
    Summaries none;
    Translation predicate(frame, none);
    auto live = frame.valid;
    auto allowed = predicate.eval(pre, frame.args, nullptr, live);
    auto domain = live && allowed && predicate.constraints();
    auto probe = [&](const Term &query) {
      z3::solver solver(z);
      configure(solver, options);
      solver.add(query);
      ctx.event("solver_check");
      return solver.check();
    };
    if (!z3::eq(live, frame.valid)) {
      auto safe = probe(frame.valid && predicate.constraints() && !live);
      if (safe == z3::unknown)
        return answer("unknown", "precondition definedness");
      if (safe == z3::sat)
        return answer("unsupported", "undefined precondition");
    }
    auto inhabited = probe(domain);
    if (inhabited == z3::unknown)
      return answer("unknown", "input domain");
    if (inhabited == z3::unsat)
      return answer("unsupported", "empty precondition domain");

    Translation graph(frame, none, &left.functions);
    live = domain;
    auto value = slots::pack(graph.eval(source.body, frame.args, nullptr, live));
    auto guard = graph.failureCode();
    std::map<NodeID, std::string> modules;
    Array units;
    size_t remaining = 32 * 1024 * 1024;
    for (auto &[node, fn] : translated.functions) {
      auto text = ctx.query("llvm_ir", node);
      if (text.size() > remaining)
        return answer("unsupported", "more than 32 MiB of LLVM IR");
      remaining -= text.size();
      units.emplace_back(Object{{"id", node.str()}, {"artifact", hash("blob", text).hex()}});
      modules.emplace(node, std::move(text));
    }
    report["modules"] = std::move(units);
    auto ir = evaluateLLVM(frame, sig, target, candidate, modules);
    report["expanded_instructions"] = ir.instructions;
    // Check guard behavior first. Return values are completely unobservable
    // on failing executions and may require costly arithmetic to compare.
    auto control = (live != ir.returned) || (guard != ir.failure) || ir.unsafe || ir.cutoff;
    auto data = live && ir.returned && value != ir.output;
    z3::solver solver(
        z, frame.logic(predicate.usesFloat() || graph.usesFloat() || ir.floating, false));
    auto mismatch = [&](const Term &difference) {
      auto violation = domain && graph.constraints() && difference;
      if (auto relaxed = abstractDivision(violation))
        if (probe(*relaxed) == z3::unsat)
          return z3::unsat;
      solver.reset();
      configure(solver, options);
      solver.add(violation);
      ctx.event("solver_check");
      return solver.check();
    };
    auto status = mismatch(control);
    if (status == z3::unsat)
      status = mismatch(data);
    if (status == z3::unknown)
      return answer("unknown", solver.reason_unknown());
    if (status == z3::unsat)
      return answer("proven");

    auto model = solver.get_model();
    bool canonical = canonicalize(ctx, solver, frame.args, model, options);
    if (!canonical)
      ctx.nonReusable();
    auto example = frame.witness(model, sig);
    example["canonical"] = canonical;
    auto selected = [&](const Term &flag) { return model.eval(flag, true).is_true(); };
    if (selected(ir.cutoff) || selected(ir.unsafe) || selected(ir.nanPath)) {
      report["unresolved_input"] = std::move(example);
      return answer("unknown",
                    selected(ir.cutoff)
                        ? "LLVM loop budget reached"
                        : "potential poison, undefined arithmetic or unconstrained NaN");
    }
    auto describe = [&](const Term &returned, const Term &code, const Term &word) -> Value {
      if (!selected(returned))
        return Object{{"guard", guardReason(model.eval(code, true).get_numeral_uint64())}};
      if (!selected(slots::valid(sig.result == Type::Bool ? word == z.bv_val(1, 64) : word,
                                 sig.result)) ||
          (sig.result == Type::Bool && !selected(z3::ule(word, z.bv_val(1, 64)))))
        return Object{{"invalid_slot_encoding", true}};
      return Object{
          {"result",
           slots::concrete(model, sig.result == Type::Bool ? word == z.bv_val(1, 64) : word,
                           sig.result)}};
    };
    example["source"] = describe(live, guard, value);
    example["lowered"] = describe(ir.returned, ir.failure, ir.output);
    report["counterexample"] = std::move(example);
    return answer("disproven",
                  selected(live != ir.returned || guard != ir.failure) ? "guard" : "result");
  } catch (const Error &e) {
    if (e.code != "unsupported")
      throw;
    return answer("unsupported", e.what());
  } catch (const z3::exception &e) {
    return answer("unknown", e.msg());
  }
}
} // namespace

void registerTranslation(Engine &engine, const Target &target, SolverOptions options) {
  engine.define("validate_translation", GRAPHC_TRANSLATION_VERSION,
                Object{{"target", target.identity()}, {"verifier", solverIdentity(options)}},
                [options, target](Context &ctx, NodeID id, const Value &args) {
                  return validate(ctx, id, args, target, options);
                });
}
} // namespace graphc::detail
