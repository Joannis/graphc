#pragma once
#include "graphc/Packages/Package.h"

namespace graphc::packages::internal {
inline constexpr std::string_view ArtifactFormat = "graphc.bundle/1";
inline constexpr std::string_view SemanticArtifactFormat = "graphc.bundle/2";
inline constexpr std::string_view GenericArtifactFormat = "graphc.bundle/3";
inline constexpr std::string_view InstalledFormat = "graphc.installation/1";

struct Bundle {
  Release release;
  Library library;
  Bindings nodes;
  static Bundle read(std::string_view bytes);
};

Node receipt(const Installation &);
void claim(Installation &, std::string_view name, NodeID id);
} // namespace graphc::packages::internal
