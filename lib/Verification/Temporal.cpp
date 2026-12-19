#include "Analysis.h"
#include "Finite.h"
#include "Reachability.h"
#include "Symbolic.h"
#include <algorithm>
#include <numeric>

namespace graphc::detail {
namespace {
using namespace finite;
constexpr std::string_view Format = "graphc.temporal/1";

Object checkFinite(Context &ctx, NodeID id, const Value &args) {
  fields(args, {"method", "initial", "events", "enabled", "max_states", "max_transitions",
                "depth", "invariant", "transition", "eventually", "recurrently", "response",
                "fair_events", "trace_offset"});
  auto sig = readSignature(ctx, id);
  bool actions = stepSignature(sig);
  Signature stateSig{{sig.parameters[1]}, Type::Bool};
  auto stateProperty = [&](const Value &source, std::string_view key) {
    return predicate(source, stateSig, false, key);
  };
  auto invariant =
      stateProperty(args.find("invariant") ? args.at("invariant") : Value(true), "invariant");
  auto step = predicate(args.find("transition") ? args.at("transition") : Value(true), sig,
                        true, "transition");
  std::map<std::string, Expr> progress;
  for (auto key : {"eventually", "recurrently"})
    if (auto *v = args.find(key))
      progress.emplace(key, stateProperty(*v, key));
  if (auto *response = args.find("response")) {
    fields(*response, {"when", "then"});
    for (auto key : {"when", "then"})
      progress.emplace(key, stateProperty(response->at(key), key));
  }
  auto offset = args.find("trace_offset") ? args.at("trace_offset").unsignedInteger() : 0;
  Object parameters;
  for (auto key : {"initial", "events", "enabled", "max_states", "max_transitions", "depth"})
    if (auto *v = args.find(key))
      parameters.emplace(key, *v);
  auto bytes = ctx.query("reachable_states", id, parameters);
  auto graph = decode(bytes);
  auto &states = graph.at("states").array(), &events = graph.at("events").array(),
       &edges = graph.at("edges").array();
  auto n = states.size();
  Network net(n);
  for (auto &edge : edges) {
    auto &data = edge.array();
    net.add(data[0].unsignedInteger(), data[1].unsignedInteger(), data[2].unsignedInteger());
  }
  std::set<size_t> fair;
  if (auto *values = args.find("fair_events")) {
    if (values->array().size() > 16 || progress.empty())
      throw Error("field", "fair_events needs a liveness goal and supports up to 16 events");
    for (auto &raw : values->array()) {
      auto event = normalize(sig.parameters[0], raw);
      auto it = std::ranges::find(events, event);
      if (it == events.end() || !fair.insert(it - events.begin()).second)
        throw Error("domain", "fair events must be distinct members of the event alphabet");
    }
  }
  bool complete = graph.at("complete").boolean();
  Object report{
      {"format", Format},
      {"method", "explicit"},
      {"model", hash("blob", bytes).hex()},
      {"closure", graph.at("closure")},
      {"states", n},
      {"transitions", edges.size()},
      {"trials", graph.at("trials")},
      {"depth", graph.at("depth")},
      {"complete", complete},
      {"all_events", graph.at("all_events")},
      {"event_count", events.size()},
      {"fair_events", args.find("fair_events") ? args.at("fair_events") : Value(Array{})}};
  if (!graph.at("all_events").boolean())
    report["events"] = events;
  auto failure = [&](std::string reason, Walk walk, std::optional<size_t> extra = {},
                     std::string guard = "") {
    std::vector<size_t> trace;
    size_t cursor = 0, last = 0;
    for (auto index : walk.edges) {
      auto &edge = net.arcs.at(index);
      if (cursor != edge.from)
        throw Error("model", "disconnected temporal witness");
      trace.push_back(edge.label);
      if (walk.repeatFrom == trace.size() - 1)
        last = cursor;
      cursor = edge.to;
    }
    if (walk.repeatFrom && (last != cursor || *walk.repeatFrom >= trace.size()))
      throw Error("model", "open temporal cycle");
    if (extra)
      trace.push_back(*extra);
    if (offset > trace.size())
      throw Error("field", "trace offset exceeds witness size");
    Object example{{"initial", states[0]},
                   {"state", states[cursor]},
                   {"length", trace.size()},
                   {"offset", offset}};
    if (!guard.empty())
      example["guard"] = guard;
    if (walk.repeatFrom)
      example["repeat_from"] = *walk.repeatFrom;
    if (walk.trigger && reason == "response")
      example["trigger"] = *walk.trigger;
    Array page;
    size_t remaining = 256 * 1024;
    for (size_t i = offset; i < trace.size(); ++i) {
      auto &event = events.at(trace[i]);
      auto cost = encode(event).size();
      if (cost > remaining || page.size() >= 1024) {
        example["next_offset"] = i;
        break;
      }
      remaining -= cost;
      page.push_back(event);
    }
    example["events"] = std::move(page);
    report["status"] = "disproven";
    report["reason"] = std::move(reason);
    report["counterexample"] = std::move(example);
    return report;
  };

  Budget budget;
  std::map<std::string, std::vector<bool>> truth;
  for (size_t i = 0; i < n; ++i) {
    std::string phase = "invariant";
    try {
      if (!budget.holds(invariant, {states[i]}))
        return failure(phase, net.path(i));
      for (auto &[key, expr] : progress) {
        phase = key;
        truth[key].push_back(budget.holds(expr, {states[i]}));
      }
    } catch (const Error &e) {
      return failure(phase, net.path(i), {}, guard(e));
    }
  }
  for (size_t i = 0; i < edges.size(); ++i) {
    auto arc = net.arcs[i];
    Value result = states[arc.to];
    if (actions)
      result = Object{{"action", edges[i].array()[3]}, {"state", result}};
    try {
      if (budget.holds(step, {events[arc.label], states[arc.from]}, result))
        continue;
      auto path = net.path(arc.from);
      path.edges.push_back(i);
      return failure("transition", std::move(path));
    } catch (const Error &e) {
      return failure("transition", net.path(arc.from), arc.label, guard(e));
    }
  }
  if (auto *bad = graph.find("failure")) {
    auto walk = net.path(bad->at("from").unsignedInteger());
    if (!bad->find("event"))
      return failure("deadlock", std::move(walk));
    return failure(bad->at("phase").string(), std::move(walk),
                   bad->at("event").unsignedInteger(), bad->at("guard").string());
  }
  if (!fair.empty() && complete && !net.lasso(std::vector<bool>(n, true), {0}, fair)) {
    report["status"] = "inconsistent";
    report["reason"] = "no infinite behavior satisfies the fairness assumptions";
    return report;
  }
  for (auto key : {"eventually", "recurrently", "then"}) {
    if (!truth.contains(key))
      continue;
    auto avoid = truth.at(key);
    avoid.flip();
    std::vector<size_t> origins;
    if (std::string_view(key) == "eventually")
      origins.push_back(0);
    else if (std::string_view(key) == "then") {
      for (size_t i = 0; i < n; ++i)
        if (truth.at("when")[i])
          origins.push_back(i);
    } else {
      origins.resize(n);
      std::iota(origins.begin(), origins.end(), 0);
    }
    if (auto cycle = net.lasso(avoid, origins, fair))
      return failure(std::string_view(key) == "then" ? "response" : key, std::move(*cycle));
  }
  if (!complete) {
    report["status"] = "unknown";
    report["reason"] = graph.at("cut");
    ctx.nonReusable();
  } else
    report["status"] = "proven";
  return report;
}

Object induct(Context &ctx, NodeID id, const Value &args, SolverOptions options) {
  using namespace symbolic;
  fields(args, {"method", "initial", "enabled", "invariant", "transition"});
  Machine machine(ctx, id);
  auto &sig = machine.signature();
  bool actions = stepSignature(sig);
  auto &state = sig.parameters[1];
  auto initial = normalize(state, args.at("initial"));
  auto invariant =
      predicate(args.at("invariant"), Signature{{state}, Type::Bool}, false, "invariant");
  auto enabled = predicate(args.find("enabled") ? args.at("enabled") : Value(true), sig,
                           false, "enabled");
  auto step = predicate(args.find("transition") ? args.at("transition") : Value(true), sig,
                        true, "transition");
  Object result{{"format", Format},
                {"method", "induction"},
                {"closure", machine.digest().hex()},
                {"all_events", true},
                {"deadlocks_checked", false}};
  Budget budget;
  Object base{{"initial", initial}, {"events", Array{}}};
  bool valid = false;
  try {
    valid = budget.holds(invariant, {initial});
  } catch (const Error &e) {
    base["guard"] = guard(e);
  }
  if (!valid) {
    result["status"] = "disproven";
    result["reason"] = "initial";
    result["counterexample"] = std::move(base);
    return result;
  }
  Inputs frame(sig);
  Summaries none;
  Translation tx(frame, none, &machine.code.functions);
  auto live = frame.valid;
  auto assume = tx.eval(invariant, {frame.args[1]}, nullptr, live, false);
  live = live && assume;
  auto canRun = tx.eval(enabled, frame.args, nullptr, live);
  live = live && canRun;
  auto output = tx.eval(machine.code.functions.at(id).body, frame.args, nullptr, live);
  auto actionOk = tx.eval(step, frame.args, &output, live);
  tx.require(live, actionOk, "transition", true, step);
  auto next = actions ? slots::part(output, sig.result, 1) : output;
  auto preserved = tx.eval(invariant, {next}, nullptr, live);
  tx.require(live, preserved, "invariant", true, invariant);
  z3::solver solver(frame.z, frame.logic(false, false));
  configure(solver, options);
  solver.add(tx.violation());
  ctx.event("solver_check");
  auto outcome = solver.check();
  if (outcome == z3::unsat) {
    result["status"] = "proven";
    return result;
  }
  if (outcome == z3::unknown) {
    ctx.nonReusable();
    result["status"] = "unknown";
    result["reason"] = solver.reason_unknown();
    return result;
  }
  auto model = solver.get_model();
  bool canonical = canonicalize(ctx, solver, frame.args, model, options);
  if (!canonical)
    ctx.nonReusable();
  auto before = slots::concrete(model, frame.args[1], state);
  auto event = slots::concrete(model, frame.args[0], sig.parameters[0]);
  bool concrete = before == initial;
  result["reason"] = tx.cause(model).reason;
  result["status"] = concrete ? "disproven" : "unknown";
  result[concrete ? "counterexample" : "checkpoint"] = Object{{"initial", before},
                                                              {"events", Array{event}},
                                                              {"abstract", !concrete},
                                                              {"canonical", canonical}};
  return result;
}

std::string verifyTemporal(Context &ctx, NodeID id, const Value &args,
                           SolverOptions options) try {
  if (args.isNull())
    throw Error("field", "provide request.initial");
  auto method = args.find("method") ? args.at("method").string() : "explicit";
  if (method == "explicit")
    return encode(checkFinite(ctx, id, args));
  if (method == "induction")
    return encode(induct(ctx, id, args, options));
  throw Error("field", "expected method explicit or induction");
} catch (const Error &e) {
  if (e.code != "budget" && e.code != "unsupported")
    throw;
  if (e.code == "budget")
    ctx.nonReusable();
  return encode(Object{{"format", Format},
                       {"status", e.code == "budget" ? "unknown" : "unsupported"},
                       {"reason", e.what()}});
} catch (const z3::exception &e) {
  ctx.nonReusable();
  return encode(Object{{"format", Format}, {"status", "unknown"}, {"reason", e.msg()}});
}
} // namespace
void registerTemporal(Engine &engine, SolverOptions options) {
  finite::registerTransitions(engine);
  engine.define("verify_temporal", GRAPHC_TEMPORAL_VERSION, solverIdentity(options),
                [options](Context &ctx, NodeID id, const Value &args) {
                  return verifyTemporal(ctx, id, args, options);
                });
}
} // namespace graphc::detail
