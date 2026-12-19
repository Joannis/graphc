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
std::string_view browserAdapter();
std::string_view browserPage();
void publishBrowserModule(const BrowserModule &, const std::filesystem::path &directory);
} // namespace graphc
