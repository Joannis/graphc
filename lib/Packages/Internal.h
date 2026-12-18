#pragma once
#include "graphc/Packages/Package.h"

namespace graphc::packages::internal {
inline constexpr int BaseSemantics = 14;
inline constexpr std::string_view ArtifactFormat = "graphc.bundle/1";
inline constexpr std::string_view SemanticArtifactFormat = "graphc.bundle/2";
inline constexpr std::string_view GenericArtifactFormat = "graphc.bundle/3";
inline constexpr std::string_view NativeArtifactFormat = "graphc.bundle/4";
inline constexpr std::string_view ServiceArtifactFormat = "graphc.bundle/5";
inline constexpr std::string_view TypedOptionsArtifactFormat = "graphc.bundle/6";
inline constexpr std::string_view ForwardingArtifactFormat = "graphc.bundle/7";
inline constexpr std::string_view InstalledFormat = "graphc.installation/1";

struct Bundle {
  Release release;
  Library library;
  Bindings nodes;
  int semantics;
  static Bundle read(std::string_view bytes);
};

void checkNativeMembers(const Snapshot &, const Manifest &, const Library &);
void checkForwarding(const Snapshot &, const Manifest &, const Library &,
                     const Installation &);
Node receipt(const Installation &, int semantics);
void claim(Installation &, std::string_view name, NodeID id);
// Assemble a new source graph for verification. Never update a selection
// or commit this scratch transaction through the package upgrade path.
void linkSource(Transaction &, const Lockfile &, const ReadArtifact &);
} // namespace graphc::packages::internal
