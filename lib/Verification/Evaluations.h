#pragma once
#include "Finite.h"

namespace graphc::detail::finite {
void registerSteps(Engine &);

// Cache an individual concrete transition independently of the schedules,
// observers and media models which use it. Charge the same semantic cost for
// a query hit as for an evaluation to make a bounded result reproducible.
struct Evaluations {
  Context &ctx;
  Budget budget;
  size_t lookups = 0;
  explicit Evaluations(Context &ctx) : ctx(ctx) {}
  Value operator()(const Machine &, const Array &);
};

// Long traces remain replayable without returning the whole search frontier.
Object tracePage(const Value &args, const Array &trace);
} // namespace graphc::detail::finite
