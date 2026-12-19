#pragma once
#include <array>
#include <string_view>

namespace graphc {
inline constexpr std::array<std::string_view, 9> TranslationStages{
    "llvm_ir", "object", "backend",       "wasm",  "gpu_mlir",
    "metal",   "wgsl",   "metal_checked", "webgpu"};
inline constexpr std::string_view deviceTranslation(std::string_view stage) {
  if (stage == "webgpu" || stage == "wgsl")
    return "wgsl";
  if (stage == "metal_checked" || stage == "metal")
    return "metal";
  return stage == "gpu_mlir" ? stage : std::string_view{};
}
} // namespace graphc
