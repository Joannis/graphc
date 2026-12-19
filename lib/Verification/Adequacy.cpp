#include "Analysis.h"
#include "Symbolic.h"
#include <algorithm>
#include <chrono>

namespace graphc::detail {
namespace {
using namespace symbolic;
using namespace std::chrono;

// The two witnesses range over canonical values, independent of any body,
// proof annotation or test suite. An indexed guarantee must hold at *every*
// index for a result to count as allowed.
struct Relation {
  Term accepted, defined;
};
Relation predicate(Inputs &frame, const Expr &expr, const Term &result) {
  Summaries none;
  Translation tx(frame, none);
  auto live = frame.z.bool_val(true);
  auto post = tx.eval(expr, frame.args, &result, live, false);
  auto defined = live && tx.constraints();
  auto accepted = defined && post;
  if (tx.proofIndex()) {
    accepted = z3::forall(*tx.proofIndex(), accepted);
    defined = z3::forall(*tx.proofIndex(), defined);
  }
  return {accepted, defined};
}

Term replace(Term formula, const Term &from, const Term &to) {
  z3::expr_vector xs(formula.ctx()), ys(formula.ctx());
  xs.push_back(from);
  ys.push_back(to);
  return formula.substitute(xs, ys);
}

struct Analysis {
  Context &ctx;
  SolverOptions options;
  steady_clock::time_point deadline;
  const Signature &sig;
  Inputs frame{sig};
  Object checks;
  bool unknown = false;

  // "exists" asks for a positive witness. Other checks search for a
  // counterexample. An exhausted budget cannot discharge either one.
  template <class Show>
  std::string test(std::string key, const Term &condition, bool exists, const Terms &values,
                   Show show) {
    auto report = [&](std::string status, Object details = {}) {
      details["status"] = status;
      checks[std::move(key)] = std::move(details);
      if (status == "unknown") {
        ctx.nonReusable();
        unknown = true;
      }
      return status;
    };
    auto remaining = [&] {
      auto time = ceil<milliseconds>(deadline - steady_clock::now()).count();
      return static_cast<unsigned>(std::max<int64_t>(0, time));
    };
    auto timeout = remaining();
    if (!timeout)
      return report("unknown", {{"reason", "analysis deadline"}});
    z3::solver solver(frame.z);
    configure(solver, {timeout, options.resourceLimit});
    solver.add(condition);
    ctx.event("solver_check");
    auto result = solver.check();
    if (result == z3::unknown)
      return report("unknown", {{"reason", solver.reason_unknown()}});
    if (result == z3::unsat)
      return report(exists ? "disproven" : "proven");
    if (exists && values.empty())
      return report("proven");
    auto model = solver.get_model();
    auto tuple = exists ? Terms{} : frame.args;
    tuple.insert(tuple.end(), values.begin(), values.end());
    timeout = remaining();
    bool canonical =
        timeout && canonicalize(ctx, solver, tuple, model, {timeout, options.resourceLimit});
    if (!canonical)
      ctx.nonReusable();
    auto example = exists ? Object{} : frame.witness(model, sig);
    example["canonical"] = canonical;
    show(example, model);
    if (exists)
      return report("proven", {{"witness", std::move(example)}});
    return report("disproven", {{"counterexample", std::move(example)}});
  }

  std::string run(const Expr &pre, const Expr &post, const std::optional<Expr> &intent,
                  bool influence) {
    auto &z = frame.z;
    Summaries none;
    Translation tx(frame, none);
    auto defined = z.bool_val(true);
    auto condition = tx.eval(pre, frame.args, nullptr, defined, false);
    auto domain = frame.valid && defined && condition && tx.constraints();
    auto bare = [](Object &, const z3::model &) {};
    auto safe = test("precondition_defined", frame.valid && !defined, false, {}, bare);
    auto inhabited = test("inhabited", domain, true, {}, bare);
    if (inhabited != "proven")
      return inhabited == "unknown" ? "unknown"
             : safe == "disproven"  ? "invalid_precondition"
                                    : "empty_domain";
    auto left = z.constant("allowed_left", valueSort(z, sig.result));
    auto right = z.constant("allowed_right", valueSort(z, sig.result));
    auto valid = slots::valid(left, sig.result);
    auto relationship = predicate(frame, post, left);
    auto allowed = valid && relationship.accepted;
    auto value = [&](Object &example, const z3::model &m) {
      example["result"] = slots::concrete(m, left, sig.result);
    };
    auto definedPost = test("postcondition_defined", domain && valid && !relationship.defined,
                            false, {left}, value);
    auto consistent = test("consistent", domain && allowed, true, {}, bare);
    if (consistent == "disproven") {
      test("total", domain, false, {}, bare);
      return "inconsistent";
    }
    auto differs = allowed && replace(allowed, left, right) && left != right;
    auto unique = test("unique", domain && differs, false, {left, right},
                       [&](Object &example, const z3::model &m) {
                         value(example, m);
                         example["alternative"] = slots::concrete(m, right, sig.result);
                       });
    std::string implied;
    if (intent) {
      auto goal = predicate(frame, *intent, left);
      implied =
          test("implies_intent", domain && allowed && !goal.accepted, false, {left}, value);
    }
    auto restricts = test("restricts_result", domain && valid && !allowed, true, {}, bare);
    // Eliminate the output existential under a negated satisfiability test.
    // In particular a satisfiable contract can still omit particular inputs.
    auto total = test("total", domain && !z3::exists(left, allowed), false, {}, bare);
    if (influence) {
      // Synthesize the smallest concrete constant implementation allowed on
      // the entire declared domain, even if the body actually uses each input.
      z3::expr_vector arguments(z);
      for (auto &arg : frame.args)
        arguments.push_back(arg);
      auto all = z3::implies(domain, relationship.accepted);
      if (!arguments.empty())
        all = z3::forall(arguments, all);
      test("constant_possible", valid && all, true, {left},
           [&](Object &example, const z3::model &model) {
             value(example, model);
             example["body"] = Array{"literal", sig.result.value(), example.at("result")};
           });
      for (size_t i = 0; i < sig.parameters.size(); ++i) {
        auto &arg = frame.args[i];
        auto other = z.constant("variation", arg.get_sort());
        // Both argument tuples have to be admitted. This measures a
        // change to the set of allowed outputs inside the declared domain.
        auto observable =
            domain && allowed && replace(domain, arg, other) && !replace(allowed, arg, other);
        test("depends_on_" + std::to_string(i), observable, true, {}, bare);
      }
    }
    if (safe == "disproven")
      return "invalid_precondition";
    if (implied == "disproven")
      return "violates_intent";
    if (total == "disproven")
      return "partial";
    if (unique == "disproven")
      return restricts == "disproven" ? "unconstrained" : "ambiguous";
    if (definedPost == "disproven")
      return "partial_predicate";
    return unknown ? "unknown" : "determinate";
  }
};

std::string adequacy(Context &ctx, NodeID id, const Value &request,
                     SolverOptions options) try {
  bool attached = ctx.kind(id) == NodeKind::Contract;
  const auto &args = request.isNull() ? Value(Object{}) : request;
  for (auto &[key, value] : args.object())
    if (key != "intent" && key != "influence" &&
        (attached || (key != "requires" && key != "ensures")))
      throw Error("field", "unexpected adequacy option: " + key);
  Value payload =
      attached ? ctx.facet(id, DependencyKind::Contract)
               : Value(Object{{"subject", id.str()},
                              {"contract",
                               Object{{"requires", args.find("requires") ? args.at("requires")
                                                                         : Value(true)},
                                      {"ensures", args.at("ensures")},
                                      {"assumptions", Array{}}}}});
  auto subject = NodeID::parse(payload.at("subject").string());
  auto sig = readSignature(ctx, subject);
  auto &contract = payload.at("contract");
  auto pre = checkPredicate(contract.at("requires"), sig, false, "contract.requires");
  auto post = checkPostcondition(contract.at("ensures"), sig);
  std::optional<Expr> intent;
  if (args.find("intent"))
    intent = checkPostcondition(args.at("intent"), sig);
  Object answer{{"format", "graphc.adequacy/1"},
                {"subject", subject.str()},
                {"statement", statementHash(payload).hex()},
                {"implementation_checked", false}};
  if (sig.effects != Effects{} || sig.hasCollections() || !sig.capabilities.empty()) {
    answer["status"] = "unsupported";
    answer["reason"] = "expected a pure inline relation";
    return encode(answer);
  }
  Analysis analysis{ctx, options,     steady_clock::now() + milliseconds(options.timeoutMs),
                    sig, Inputs(sig), {}};
  answer["status"] = analysis.run(pre, post, intent,
                                  args.find("influence") && args.at("influence").boolean());
  answer["checks"] = std::move(analysis.checks);
  return encode(answer);
} catch (const Error &e) {
  if (e.code != "unsupported")
    throw;
  ctx.nonReusable();
  return encode(Object{
      {"format", "graphc.adequacy/1"}, {"status", "unsupported"}, {"reason", e.what()}});
} catch (const z3::exception &e) {
  ctx.nonReusable();
  return encode(
      Object{{"format", "graphc.adequacy/1"}, {"status", "unknown"}, {"reason", e.msg()}});
}
} // namespace

void registerAdequacy(Engine &engine, SolverOptions options) {
  auto env = solverIdentity(options).object();
  env["analysis_logic"] = "ALL";
  engine.define("spec_adequacy", GRAPHC_ADEQUACY_VERSION, env,
                [options](Context &ctx, NodeID id, const Value &args) {
                  return adequacy(ctx, id, args, options);
                });
}
} // namespace graphc::detail
