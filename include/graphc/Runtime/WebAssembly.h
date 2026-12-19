#pragma once
#include "graphc/Lowering/Compiler.h"
#include <filesystem>

namespace graphc {
struct BrowserModule {
  std::string bytes;
  Object manifest;
};
// Explicit final link. Individual target objects remain independently cached.
BrowserModule linkWebAssembly(Engine &, NodeID);
BrowserModule linkWebGPU(Engine &, NodeID);
inline constexpr std::string_view TensorBrowserFormat = "graphc.tensor-browser/1";
BrowserModule linkBrowserTensor(Engine &, NodeID, const Value *shapes, bool webgpu);
std::string_view browserAdapter();
std::string_view browserPage();
void publishBrowserModule(const BrowserModule &, const std::filesystem::path &directory);
} // namespace graphc
