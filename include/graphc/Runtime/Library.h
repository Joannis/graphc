#pragma once

#include "graphc/Lowering/Compiler.h"

namespace graphc {
// A stable name for both an exported object and its archive member.
std::string objectFilename(NodeID id);

// Supply trusted, materialized compileUnits results for one target. The bytes
// include the linker's symbol index and no references to external files.
// Link one implementation of graphc_fail separately (e.g. cFailureHandler()).
std::string staticLibrary(const Target &, std::span<const CompiledUnit> units);
} // namespace graphc
