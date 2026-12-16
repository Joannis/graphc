#pragma once
#include "graphc/Graph/Store.h"

namespace graphc::api {
// Batch-local names never enter a stored semantic payload as references.
// Allocate the entire set before the first operation for forward calls.
Object bindReferences(const Value &request);
void resolveReferences(const Object &refs, const Transaction &draft, std::string_view action,
                       Value &args);
} // namespace graphc::api
