#pragma once
#include "graphc/Lowering/Compiler.h"
namespace graphc {
void registerAccelerator(Engine &);
inline bool acceleratorFormat(std::string_view format) {
  return format == "gpu_mlir" || format == "metal" || format == "wgsl";
}
} // namespace graphc
