#pragma once

#include "graphc/Query/Query.h"
#include <filesystem>

namespace graphc {

// Administrative interface only. Never accept worker pins or signing paths
// from program data, graph edits or requests to graph-mcp.
class CacheExchange {
public:
  using Path = std::filesystem::path;
  static Digest createWorker(const Path &key);
  // Only includes entries already validated against this snapshot in lookup-only mode.
  static Value publish(const Engine &validated, const Path &directory, const Path &key);
  static Value ingest(Store &store, const Path &directory, Digest manifest,
                      Digest trustedWorker);
  // Requires an offline store. Derived results can depend on any imported entry.
  static int64_t clear(Store &store);
};

} // namespace graphc
