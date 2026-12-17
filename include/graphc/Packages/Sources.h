#pragma once

#include "graphc/Packages/Package.h"
#include <filesystem>

namespace graphc::packages {
// Only the launcher opens a source configuration. A session can resolve
// releases and load a pinned local artifact. It cannot change source trust.
class Sources {
public:
  static constexpr std::string_view Format = "graphc.sources/1";
  static Sources open(const Value &config, const std::filesystem::path &base = ".");
  std::span<const Release> catalog() const { return entries; }
  std::string read(Digest digest) const;

private:
  std::vector<Release> entries;
  std::map<Digest, std::filesystem::path> paths;
};

struct Index {
  static constexpr std::string_view Format = "graphc.index/1";
  Digest digest;
  size_t count;
  Value config(const std::filesystem::path &directory) const;
};

// Create immutable, content-addressed files on the local filesystem.
// The operator distributes a reviewed index digest independently.
void storeArtifact(const std::filesystem::path &directory, const Artifact &);
// Index exactly these artifacts, independent of any other files in the store.
Index storeCatalog(const std::filesystem::path &directory, std::span<const Artifact>);
Index indexDirectory(const std::filesystem::path &directory);
// Import a pinned local directory or HTTPS registry. The optional HTTP
// exception is limited to a literal loopback address and explicit port.
Index fetch(std::string_view source, Digest expected, const std::filesystem::path &directory,
            bool allowLoopback = false);
} // namespace graphc::packages
