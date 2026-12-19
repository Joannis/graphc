#pragma once
#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"

namespace graphc::certificate {
inline constexpr std::string_view Format = "graphc.certificate/1";
inline constexpr std::string_view Theorem = "graphc.theorem/1";

// The pin must be obtained independently of the untrusted proof. Checking
// requires no store, target, external tool, native execution or solver.
Digest pin(const Value &theorem);
Object check(const Value &certificate, Digest expected);
} // namespace graphc::certificate
