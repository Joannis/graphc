#pragma once

#include "Cache.h"
#include <condition_variable>

namespace graphc {
// A batch has one coordinator, immutable definitions and private recursion
// stacks per worker. Workers share memoization and a bounded write buffer.
struct Engine::Batch {
  explicit Batch(Engine &parent) : parent(parent) {}
  Engine &parent;
  std::mutex mutex;
  std::condition_variable changed;
  std::map<Digest, Engine *> owners;
  std::map<Engine *, Digest> waiting;
  std::once_flag resolve;
  Digest resolved(NodeID id);
  std::mutex writeMutex;
  std::vector<PendingResult> pending;
  size_t pendingBytes = 0;
  std::exception_ptr writeError;
  void record(PendingResult entry);
  void flush();
  void finish();

  struct Lease {
    Lease(Batch &batch, Engine &worker, Digest key, NodeID id, bool needBytes);
    Lease(const Lease &) = delete;
    ~Lease();
    Batch &batch;
    Digest key;
    std::optional<MemoEntry> cached;
  };
};
} // namespace graphc
