#pragma once
#include "graphc/Lowering/Compiler.h"
namespace graphc {
void registerAccelerator(Engine &);
Type acceleratorScalar(const Signature &);
Object acceleratorLayout(const Signature &);
inline bool vendorAccelerator(std::string_view name) {
  return name == "adreno" || name == "cuda" || name == "rocm" || name == "qnn";
}
inline bool acceleratorFormat(std::string_view format) {
  return format == "gpu_mlir" || format == "metal" || format == "wgsl" ||
         vendorAccelerator(format);
}
inline std::string_view deviceQuery(std::string_view device) {
  if (device == "metal" || device == "metal_checked")
    return "metal";
  return vendorAccelerator(device) ? device : std::string_view{};
}
} // namespace graphc
