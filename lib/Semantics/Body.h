#pragma once
#include "../Graph/Operands.h"
#include "graphc/Semantics/Function.h"

namespace graphc::detail {
std::optional<DiagnosticLocation> location(std::string_view field, const Value &root,
                                           const Value &site);
Error located(const Error &error, std::string_view field, const Value &root,
              const Value &site);
} // namespace graphc::detail
