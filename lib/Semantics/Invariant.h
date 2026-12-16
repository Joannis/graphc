#pragma once
#include "graphc/Semantics/Function.h"

namespace graphc::detail {
// The invariant binds to one outer fold in a strict evaluation context.
// All folds within that expression still use bounded expansion.
const Expr &inductionFold(const Expr &body);
Expr checkInvariant(const Value &predicate, const Function &fn);
} // namespace graphc::detail
