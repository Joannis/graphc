#include "Evaluations.h"

namespace graphc::detail::finite {
namespace {
std::string evaluate(Context &ctx, NodeID id, const Value &args) {
  Machine fn(ctx, id);
  Budget budget;
  auto initial = budget.remaining;
  Object report;
  try {
    report["value"] = fn.run(budget, args.array());
  } catch (const Error &e) {
    report["guard"] = guard(e);
  }
  report["cost"] = initial - budget.remaining;
  return encode(report);
}
} // namespace

void registerSteps(Engine &engine) {
  engine.define("finite_step", GRAPHC_FINITE_STEP_VERSION,
                Object{{"semantics", SemanticsVersion}, {"version", 1}}, evaluate);
}

Value Evaluations::operator()(const Machine &machine, const Array &args) {
  // Bound dependency fanout. Larger explorations already hold the same
  // checked program and can evaluate the remaining steps in memory.
  if (++lookups > 128)
    return machine.run(budget, args);
  auto report = decode(ctx.query("finite_step", machine.id, args));
  auto cost = report.at("cost").unsignedInteger();
  if (cost > budget.remaining)
    throw Error("budget", "model evaluation budget reached");
  budget.remaining -= cost;
  if (auto *why = report.find("guard"))
    throw Error("predicate_" + why->string(), "guard in model evaluation");
  return report.at("value");
}

Object tracePage(const Value &args, const Array &trace) {
  size_t offset = args.find("trace_offset") ? args.at("trace_offset").unsignedInteger() : 0;
  if (offset > trace.size())
    throw Error("field", "trace offset exceeds witness size");
  Object result{{"length", trace.size()}, {"offset", offset}};
  Array page;
  size_t remaining = 256 * 1024;
  for (size_t i = offset; i < trace.size(); ++i) {
    auto cost = encode(trace[i]).size();
    if (cost > remaining || page.size() >= 1024) {
      result["next_offset"] = i;
      break;
    }
    remaining -= cost;
    page.push_back(trace[i]);
  }
  result["trace"] = std::move(page);
  return result;
}
} // namespace graphc::detail::finite
