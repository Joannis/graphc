#pragma once
#include "graphc/Lowering/Compiler.h"
#include <filesystem>

namespace graphc {
struct BrowserModule {
  std::string bytes;
  Object manifest;
  // Ranges of the linked WebAssembly modules within the final output.
  struct Image {
    size_t offset, length;
  };
  std::map<NodeID, Image> images{};
  // Re-read the final publication, including nested tensor manifests.
  std::map<NodeID, Digest> shaderArtifacts() const;
};
// A separately tracked link used for validation. Publication performs
// its own link and compares the resulting bytes with the reviewed ones.
void registerBrowserLink(Engine &);
// Explicit final link. Individual target objects remain independently cached.
BrowserModule linkWebAssembly(Engine &, NodeID);
BrowserModule linkWebGPU(Engine &, NodeID);
inline constexpr std::string_view TensorBrowserFormat = "graphc.tensor-browser/1";
BrowserModule linkBrowserTensor(Engine &, NodeID, const Value *shapes, bool webgpu);
std::string_view browserAdapter();
std::string_view browserPage();
void publishBrowserModule(const BrowserModule &, const std::filesystem::path &directory);
} // namespace graphc
