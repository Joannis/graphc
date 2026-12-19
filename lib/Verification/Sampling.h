#pragma once
#include "graphc/Semantics/Function.h"

namespace graphc::detail {
std::vector<Array> samples(const Signature &sig, int64_t seed, size_t count);
// Ground evaluation reuses the property semantics with explicit, checked
// call bodies. The caller must enforce the supported pure fragment.
Value evaluateGround(const Expr &, const Array &, const Value &result,
                     const std::map<NodeID, Function> &, size_t &budget);
// Only for a typed, call-free predicate returned by checkPredicate.
bool evaluateProperty(const Expr &predicate, const Value &source, const Array &args,
                      const Value &result, std::string_view input = {},
                      std::string_view output = {});
} // namespace graphc::detail
