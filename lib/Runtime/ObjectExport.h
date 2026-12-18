#pragma once

#include <string>

namespace llvm {
class MemoryBufferRef;
class Triple;
} // namespace llvm

namespace graphc::host {
// Inspect an object produced by a trusted compiler for an archive or
// adapter. This packaging check is independent of the worker object reader.
void requireExport(const llvm::Triple &, llvm::MemoryBufferRef, const std::string &symbol,
                   const std::string &node = {});
} // namespace graphc::host
