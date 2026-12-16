#pragma once

#include "graphc/Query/Query.h"
#include <condition_variable>

namespace graphc {
// A batch has one coordinator, immutable definitions and private recursion
// stacks per worker. Only memoization and the wait graph need synchronization.
struct Engine::Batch {
  explicit Batch(Engine &parent) : parent(parent) {}
  Engine &parent;
  std::mutex mutex;
  std::condition_variable changed;
  std::map<Digest, Engine *> owners;
  std::map<Engine *, Digest> waiting;
  std::once_flag resolve;
  Digest resolved(NodeID id);

  struct Lease {
    Lease(Batch &batch, Engine &worker, Digest key, NodeID id);
    Lease(const Lease &) = delete;
    ~Lease();
    Batch &batch;
    Digest key;
    std::optional<QueryResult> cached;
  };
};
} // namespace graphc
