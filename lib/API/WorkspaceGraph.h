#pragma once

#include "graphc/Packages/Package.h"

namespace graphc::api::workspace_graph {
struct Member {
  packages::Manifest manifest;
  Value exports, batch, adapter;
};

using Documents = std::map<std::string, Value, std::less<>>;
Documents scaffold(const packages::Manifest &);
Value sourceBatch(NodeID module, const Documents &, bool segmented = false,
                  Object aliases = {});
Member prepare(const packages::Manifest &, const Documents &files);
// Create the local graph on top of already selected dependencies. Returns
// the checked public declarations. Verification is required before packing.
Module assemble(Transaction &, const Member &);
} // namespace graphc::api::workspace_graph
