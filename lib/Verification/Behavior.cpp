#include "../Graph/Operands.h"
#include "Analysis.h"
#include "ClosedProgram.h"
#include "Symbolic.h"

namespace graphc::detail {
namespace {
using namespace symbolic;
constexpr auto Format = "graphc.behavior/1";

// Extract trace projections before invoking the ordinary typed contract
// checker. A projection becomes a private parameter and a path-sensitive
// definedness check. Public [arg,i] always uses the original arity.
struct Projection {
  std::string kind, operation;
  size_t occurrence, argument;
  Type type;
};
struct Observations {
  Signature sig;
  size_t arity = sig.parameters.size();
  std::vector<Projection> fields;

  void extract(Value &expr) {
    auto *args = std::get_if<Array>(&expr.data);
    if (!args || args->empty())
      return;
    auto &op = args->front().string();
    if (op == "arg" && args->size() == 2 && args->at(1).unsignedInteger() >= arity)
      throw Error("type", "argument index out of bounds");
    if (op != "call_count" && op != "call_result" && op != "call_arg" && op != "call_order") {
      eachOperand(expr, [&](Value &child, size_t, auto) { extract(child); });
      return;
    }
    const bool count = op == "call_count", parameter = op == "call_arg";
    if (args->size() != (count ? 2 : parameter ? 4 : 3))
      throw Error("arity", "incorrect number of operands for " + op);
    auto &name = args->at(1).string();
    auto operation = sig.capabilities.find(name);
    if (operation == sig.capabilities.end())
      throw Error("capability", "undeclared observation " + name);
    auto &endpoint = operation->second;
    auto i = count ? 0 : args->at(2).unsignedInteger();
    auto j = parameter ? args->at(3).unsignedInteger() : 0;
    if (fields.size() >= 128 || i >= 256 || (parameter && j >= endpoint.parameters.size()))
      throw Error("range",
                  "expected up to 128 projections, occurrence 0..255 and a valid argument");
    auto type = parameter             ? endpoint.parameters[j]
                : op == "call_result" ? endpoint.result
                                      : Type::I64;
    fields.push_back({op, name, i, j, type});
    expr = Array{"arg", sig.parameters.size()};
    sig.parameters.push_back(type);
    sig.parameters.push_back(Type::Bool);
  }

  void guard(Expr &expr) const {
    if (expr.op == Op::Argument && static_cast<size_t>(expr.number) >= arity) {
      auto defined = Expr{Op::Argument, Type::Bool, expr.number + 1};
      expr = Expr{Op::Assert, expr.type, 0, {}, {defined, expr}};
      return;
    }
    for (auto &child : expr.inputs)
      guard(child);
  }
  Expr check(Value post, bool cover = false) {
    extract(post);
    auto checked =
        cover ? checkPredicate(post, sig, true, "covers") : checkPostcondition(post, sig);
    guard(checked);
    return checked;
  }

  Terms bind(const Inputs &frame, const ExternalTrace &trace) const {
    auto args = frame.args;
    auto &z = frame.valid.ctx();
    auto zero = z.bv_val(0, 64), one = z.bv_val(1, 64);
    for (auto &f : fields) {
      auto order = zero, count = zero;
      auto value =
          f.type == Type::Bool ? z.bool_val(false) : z.bv_val(0, 64 * f.type.width());
      auto index = z.bv_val(static_cast<uint64_t>(f.occurrence), 64);
      for (auto &event : trace) {
        auto increment = z3::ite(event.active, one, zero);
        if (event.operation == f.operation) {
          if (f.kind != "call_count") {
            auto observation = f.kind == "call_order"    ? order
                               : f.kind == "call_result" ? event.result
                                                         : event.arguments.at(f.argument);
            value = z3::ite(event.active && count == index, observation, value);
          }
          count = count + increment;
        }
        order = order + increment;
      }
      args.push_back(f.kind == "call_count" ? count : value);
      args.push_back(f.kind == "call_count" ? z.bool_val(true) : z3::ult(index, count));
    }
    return args;
  }
};

Value transcript(const Signature &sig, const ExternalTrace &trace, const z3::model &model) {
  Array calls;
  for (auto &event : trace) {
    if (!model.eval(event.active, true).is_true())
      continue;
    auto &endpoint = sig.capabilities.at(event.operation);
    Array args;
    for (size_t i = 0; i < event.arguments.size(); ++i)
      args.push_back(slots::concrete(model, event.arguments[i], endpoint.parameters[i]));
    calls.emplace_back(
        Object{{"case", 0},
               {"name", event.operation},
               {"args", std::move(args)},
               {"result", slots::concrete(model, event.result, endpoint.result)}});
  }
  return Object{{"format", "graphc.replay/1"},
                {"capabilities", capabilityTable(sig.capabilities)},
                {"calls", std::move(calls)}};
}

std::string behavior(Context &ctx, NodeID subject, const Value &request,
                     SolverOptions options) try {
  if (request.isNull() || !request.find("ensures"))
    throw Error("field", "behavior requires a typed ensures predicate");
  for (auto &[key, value] : request.object())
    if (key != "requires" && key != "ensures" && key != "covers")
      throw Error("field", "unexpected behavior field " + key);
  auto code = readProgram(ctx, subject, [](const Function &fn) {
    if (fn.taskGroup)
      throw Error("unsupported", "cannot model asynchronous events as synchronous calls",
                  fn.id.str());
    for (auto &[name, op] : fn.sig.capabilities)
      if (op.buffers)
        throw Error("unsupported", "buffered adapter outside inline trace model: " + name,
                    fn.id.str());
    requireModeledMemory(fn, fn.sig.effects.memory, true);
  });
  auto &fn = code.functions.at(subject);
  auto &sig = fn.sig;
  auto pre = checkPredicate(request.find("requires") ? request.at("requires") : Value(true),
                            sig, false, "requires");
  Observations observations{sig, sig.parameters.size(), {}};
  auto post = observations.check(request.at("ensures"));
  std::optional<Expr> cover;
  if (auto *desired = request.find("covers"))
    cover = observations.check(*desired, true);
  Inputs frame(sig, sig.effects.memory);
  auto &z = frame.z;
  ExternalTrace trace;
  Translation tx(frame, code.summaries, &code.functions);
  tx.observe(trace);
  auto defined = frame.valid;
  auto requiresValue = tx.eval(pre, frame.args, nullptr, defined);
  auto domain = defined && requiresValue && tx.constraints();
  Object result{
      {"format", Format},
      {"subject", subject.str()},
      {"functions", code.functions.size()},
      {"closure", code.closures.at(subject).digest.hex()},
      {"boundary", sig.capabilities.empty() ? "graph" : "arbitrary_typed_replies"},
      {"fresh_arena", sig.effects.memory},
      {"statement",
       hash("behavior/1", encode(Array{subject.str(), sig.description(), request})).hex()}};
  auto finish = [&](std::string status, std::string reason = {}) {
    result["status"] = status;
    if (!reason.empty())
      result["reason"] = std::move(reason);
    if (status == "unknown")
      ctx.nonReusable();
    return encode(result);
  };
  if (pre.op != Op::Boolean || !pre.number) {
    z3::solver eligible(z, frame.logic(tx.usesFloat(), sig.effects.output));
    configure(eligible, options);
    eligible.add(domain);
    ctx.event("solver_check");
    auto status = eligible.check();
    if (status == z3::unknown)
      return finish("unknown", eligible.reason_unknown());
    if (status == z3::unsat)
      return finish("unsupported", "empty precondition domain");
  }

  auto live = domain;
  auto output = tx.eval(fn.body, frame.args, nullptr, live);
  auto returned = live;
  auto bound = observations.bind(frame, trace);
  auto assertion = tx.eval(post, bound, &output, live);
  tx.require(live, assertion, "postcondition", true, post);
  result["external_sites"] = trace.size();
  z3::solver solver(z, frame.logic(tx.usesFloat(), sig.effects.output));
  configure(solver, options);
  solver.add(tx.violation());
  ctx.event("solver_check");
  auto status = solver.check();
  if (status == z3::unknown)
    return finish("unknown", solver.reason_unknown());
  if (status == z3::unsat) {
    // Universal implications alone would allow an implementation to reject
    // every request. Optionally require an actual path in this model.
    if (cover) {
      auto reached = returned;
      auto condition = tx.eval(*cover, bound, &output, reached, false);
      z3::solver scenario(z, frame.logic(tx.usesFloat(), sig.effects.output));
      configure(scenario, options);
      scenario.add(reached && condition && tx.constraints());
      ctx.event("solver_check");
      auto found = scenario.check();
      if (found == z3::unknown)
        return finish("unknown", scenario.reason_unknown());
      result["covered"] = found == z3::sat;
      if (found == z3::unsat)
        return finish("disproven", "requested scenario is unreachable");
    }
    return finish("proven");
  }

  auto model = solver.get_model();
  bool canonical = false;
  if (trace.empty()) {
    canonical = selectWitness(ctx, solver, frame, tx.proofIndex(), model, options);
  } else if (!frame.input && !frame.memoryBytes && frame.collections.empty()) {
    auto tuple = frame.args;
    for (auto &event : trace)
      tuple.push_back(event.result);
    if (tx.proofIndex())
      tuple.push_back(*tx.proofIndex());
    canonical = canonicalize(ctx, solver, tuple, model, options);
  }
  if (!canonical)
    ctx.nonReusable();
  auto example = frame.witness(model, sig);
  example["canonical"] = canonical;
  example["reason"] = tx.cause(model).reason;
  if (tx.proofIndex())
    example["proof_index"] = slots::concrete(model, *tx.proofIndex(), Type::I64);
  if (!sig.capabilities.empty())
    example["replay"] = transcript(sig, trace, model);
  if (model.eval(returned, true).is_true()) {
    example["actual"] = slots::concrete(model, output, sig.result);
    if (sig.effects.output)
      tx.describeOutput(example, model);
  }
  result["counterexample"] = std::move(example);
  return finish("disproven");
} catch (const Error &e) {
  if (e.code != "unsupported")
    throw;
  ctx.nonReusable();
  return encode(Object{
      {"format", Format}, {"status", "unsupported"}, {"reason", e.what()}, {"node", e.node}});
} catch (const z3::exception &e) {
  ctx.nonReusable();
  return encode(Object{{"format", Format}, {"status", "unknown"}, {"reason", e.msg()}});
}
} // namespace

void registerBehavior(Engine &engine, SolverOptions options) {
  engine.define("verify_behavior", GRAPHC_BEHAVIOR_VERSION, solverIdentity(options),
                [options](Context &ctx, NodeID id, const Value &args) {
                  return behavior(ctx, id, args, options);
                });
}
} // namespace graphc::detail
