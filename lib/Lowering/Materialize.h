#pragma once
#include "graphc/Lowering/Compiler.h"

namespace graphc::detail {
// Read only the implementations of explicitly inline external wrappers.
std::string checkedModule(Context &, NodeID);
std::string runtimeModule(Context &, NodeID, bool localByteBuffers);
} // namespace graphc::detail
