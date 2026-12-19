#pragma once
#include "graphc/Lowering/Compiler.h"
namespace graphc {
void registerAccelerator(Engine &);
Type acceleratorScalar(const Signature &);
Object acceleratorLayout(const Signature &);
inline bool acceleratorFormat(std::string_view format) {
  return format == "gpu_mlir" || format == "metal" || format == "wgsl";
}
} // namespace graphc
