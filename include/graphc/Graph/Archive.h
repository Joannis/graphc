#pragma once
#include "graphc/Graph/Store.h"
#include <filesystem>

namespace graphc {
// A portable program snapshot contains graph data only. It never contains
// query records, object code, worker trust settings or branch history.
Digest archiveDigest(const Snapshot &snapshot);
Digest writeArchive(const Snapshot &snapshot, const std::filesystem::path &destination);

enum class ImportMode { Empty, Compose };
struct ImportedArchive {
  Transaction draft;
  Digest digest;
  // Just the imported semantic bindings. Equal local revisions retain their
  // original metadata during composition.
  Snapshot content;
  size_t reused = 0, metadataPreserved = 0;
};
// Decode into an isolated draft. Compose adds only missing bindings and
// rejects revision conflicts. The caller must enforce
// publication policy and commit explicitly. The store must outlive the draft.
ImportedArchive readArchive(Store &store, const std::filesystem::path &source,
                            std::optional<Digest> expected = {},
                            std::string_view branch = "main",
                            ImportMode mode = ImportMode::Empty);
} // namespace graphc
