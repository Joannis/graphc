#pragma once
#include "Matching.h"

namespace graphc::library {
inline constexpr std::string_view BoundModel = "graphc.bounds/1";

// An optional invocation domain. Its predicate is materialized in a planned
// entry as a guard and is also part of any proof of the wrapper.
Value sizeGuard(const Signature &, const Value &sizes);
void validateSizes(const Value &sizes);
void registerBounds(Engine &);

std::string_view metric(std::string_view key);
bool aggregateMetric(std::string_view key);
bool boundEvidence(std::string_view name);
int64_t costRank(const Value &upper);
bool needsBounds(const Value &request);
Object checkBounds(const Object &resources, const Value &request);
struct Analysis {
  Object resources;
  Value pin;
  Array sites;
  Object checkPlan(const Value &request) const;
};
Analysis analyze(Engine &, NodeID root, const Value &request);
} // namespace graphc::library
