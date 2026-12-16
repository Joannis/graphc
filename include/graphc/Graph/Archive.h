#pragma once
#include "graphc/Graph/Store.h"
#include <filesystem>

namespace graphc {
// A portable program snapshot contains graph data only. It never contains
// query records, object code, worker trust settings or branch history.
Digest writeArchive(const Snapshot &snapshot, const std::filesystem::path &destination);

struct ImportedArchive {
  Transaction draft;
  Digest digest;
};
// Decode into an isolated draft on an empty branch. The caller must enforce
// publication policy and commit explicitly. The store must outlive the draft.
ImportedArchive readArchive(Store &store, const std::filesystem::path &source,
                            std::optional<Digest> expected = {},
                            std::string_view branch = "main");
} // namespace graphc
