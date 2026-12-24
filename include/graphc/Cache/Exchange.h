#pragma once

#include "graphc/Query/Query.h"
#include <filesystem>

namespace graphc {

// Administrative interface only. Never accept worker pins or signing paths
// from program data, graph edits or requests to graph-mcp.
class CacheExchange {
public:
  using Path = std::filesystem::path;
  // TestsOnly transfers passing test observations without executable artifacts,
  // replayed capabilities or proof results. It still requires a trusted signer.
  enum class Scope { All, TestsOnly };
  static Digest createWorker(const Path &key);
  // Only includes entries validated in lookup-only mode against a snapshot
  // or closed projection of a snapshot whose commit number and semantic
  // digest match the producer's store.
  static Value publish(const Engine &validated, const Path &directory, const Path &key,
                       Scope scope = Scope::All);
  static Value ingest(Store &store, const Path &directory, Digest manifest,
                      Digest trustedWorker, std::optional<Digest> expectedSnapshot = {},
                      Scope scope = Scope::All);
  // Requires an offline store. Derived results can depend on any imported entry.
  static int64_t clear(Store &store);
};

} // namespace graphc
