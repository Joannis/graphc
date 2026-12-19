#pragma once

#include "graphc/Graph/Value.h"

namespace graphc::packages::internal {
// Check the same immutable bytes used for publication or linking. The
// native or transport contract must already have passed shape validation.
void checkNativeImports(const Value &contract, std::string_view bytes);
} // namespace graphc::packages::internal
