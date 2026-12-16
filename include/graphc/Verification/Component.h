#pragma once
#include "graphc/Graph/Graph.h"

namespace graphc {
// A self-contained library comprises one export module, the functions it
// reaches and all tests, contracts and proof requests attached to them.
// These operations inspect membership. Verification is a separate step.
Snapshot moduleSnapshot(const Snapshot &source, NodeID module);
NodeID componentRoot(const Snapshot &component);
} // namespace graphc
