#pragma once

#include "graphc/API/Session.h"
#include "graphc/Packages/Package.h"

namespace graphc::api::standard {
Value list(std::string_view selected);
packages::Manifest application();
// Use the same embedded recipes, package boundaries and tested policy in
// CLI bootstraps and workspace builds. The caller owns the verification cache.
Value build(Store &, const SessionOptions &, std::vector<packages::Artifact> &,
            const packages::Manifest *project = nullptr);
} // namespace graphc::api::standard
