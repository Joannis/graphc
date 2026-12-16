#pragma once
#include "graphc/Semantics/Function.h"

namespace graphc::detail {
std::vector<Array> samples(const Signature &sig, int64_t seed, size_t count);
// Only for a typed, call-free predicate returned by checkPredicate.
bool evaluateProperty(const Expr &predicate, const Value &source, const Array &args,
                      const Value &result, std::string_view input = {},
                      std::string_view output = {});
} // namespace graphc::detail
