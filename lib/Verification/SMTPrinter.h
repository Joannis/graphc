#pragma once
#include <string>
#include <z3++.h>

namespace graphc::detail {
std::string script(const z3::expr &formula, const char *logic);
} // namespace graphc::detail
