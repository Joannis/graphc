#pragma once

#include "graphc/Graph/Store.h"

namespace graphc::api {
Value coordinate(Store &, std::string_view op, const Value &args);
void attachClaims(Transaction &, const Value &args);
} // namespace graphc::api
