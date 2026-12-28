#include "Parallel.h"
#include <algorithm>
#include <atomic>
#include <pthread.h>
#include <system_error>

namespace graphc {
namespace {
// A query can follow an entire chain of contract assumptions. Default
// pthread stacks on some hosts are too small even for a valid cold chain.
// Keep the task at a stable address until the join, including on unwind.
class WorkerThread {
public:
  explicit WorkerThread(std::function<void()> task) : task(std::move(task)) {
    pthread_attr_t attributes;
    check(pthread_attr_init(&attributes));
    int error = pthread_attr_setstacksize(&attributes, 16 * 1024 * 1024);
    if (!error)
      error = pthread_create(&handle, &attributes, start, this);
    pthread_attr_destroy(&attributes);
    check(error);
  }
  WorkerThread(const WorkerThread &) = delete;
  ~WorkerThread() {
    if (pthread_join(handle, nullptr))
      std::terminate();
  }

private:
  static void check(int error) {
    if (error)
      throw Error("worker", "query thread: " + std::generic_category().message(error));
  }
  static void *start(void *argument) {
    static_cast<WorkerThread *>(argument)->task();
    return nullptr;
  }
  std::function<void()> task;
  pthread_t handle{};
};

void merge(QueryStats &into, const QueryStats &from) {
  into.executions += from.executions;
  into.reused += from.reused;
  into.memoryHits += from.memoryHits;
  into.validations += from.validations;
  into.blobReads += from.blobReads;
  into.fingerprintHits += from.fingerprintHits;
  into.unchangedOutputs += from.unchangedOutputs;
  into.changedOutputs += from.changedOutputs;
  into.failures += from.failures;
  into.durationNanos += from.durationNanos;
  into.executedNodes.insert(into.executedNodes.end(), from.executedNodes.begin(),
                            from.executedNodes.end());
}
} // namespace

void Engine::includeStatistics(const Engine &other) {
  if (&other == this)
    throw Error("query", "cannot aggregate engine statistics twice");
  for (const auto &[name, stats] : other.counters)
    merge(counters.at(name), stats);
  for (const auto &[event, n] : other.eventsByName)
    eventsByName[event] += n;
}

Digest Engine::Batch::resolved(NodeID id) {
  std::call_once(resolve, [&] {
    if (!parent.groups)
      parent.groups = parent.snapshot.resolved();
  });
  return parent.groups->at(id);
}

void Engine::Batch::record(PendingResult entry) {
  std::lock_guard lock(writeMutex);
  if (writeError)
    std::rethrow_exception(writeError);
  pendingBytes += entry.result.bytes.size() + entry.identity.size() + entry.trace.size();
  pending.push_back(std::move(entry));
  {
    // Keep uncommitted results available to other workers until the
    // corresponding group is durable. Record and eviction use the same order.
    std::lock_guard memoLock(mutex);
    parent.saveMemo(pending.back().result, true, true);
  }
  if (pending.size() >= 4096 || pendingBytes >= 4 * 1024 * 1024)
    flush();
}

void Engine::Batch::flush() {
  if (pending.empty())
    return;
  try {
    Cache(parent.store).record(pending);
    {
      std::lock_guard lock(mutex);
      for (auto it = pending.rbegin();
           it != pending.rend() && parent.memoPayloadBytes > MemoPayloadLimit; ++it) {
        auto &entry = parent.memo.at(it->result.identity);
        parent.memoPayloadBytes -= entry.result.bytes.size();
        std::string{}.swap(entry.result.bytes);
        entry.loaded = false;
      }
    }
    pending.clear();
    pendingBytes = 0;
  } catch (...) {
    writeError = std::current_exception();
    throw;
  }
}

void Engine::Batch::finish() {
  // Only called after all workers join. A write failure fails the entire
  // batch even if a body caught an exception from a nested query.
  try {
    if (writeError)
      std::rethrow_exception(writeError);
    flush();
  } catch (...) {
    parent.memo.clear();
    parent.memoPayloadBytes = 0;
    throw;
  }
}

Engine::Batch::Lease::Lease(Batch &state, Engine &worker, Digest identity, NodeID id,
                            bool needBytes)
    : batch(state), key(identity) {
  std::unique_lock lock(batch.mutex);
  while (true) {
    auto &memo = batch.parent.memo;
    if (auto result = memo.find(key); result != memo.end()) {
      cached = result->second.copyFor(needBytes);
      return;
    }
    auto [owner, acquired] = batch.owners.emplace(key, &worker);
    if (acquired)
      return;
    // Each worker can wait for at most one query. Follow the actual owners
    // under the lock, so a change of ownership cannot leave a stale edge.
    for (auto cursor = owner; cursor != batch.owners.end();) {
      if (cursor->second == &worker)
        throw Error("query_cycle", "cyclic dependency between queries", id.str());
      auto waiting = batch.waiting.find(cursor->second);
      if (waiting == batch.waiting.end())
        break;
      cursor = batch.owners.find(waiting->second);
    }
    batch.waiting.emplace(&worker, key);
    batch.changed.wait(lock);
    batch.waiting.erase(&worker);
  }
}

Engine::Batch::Lease::~Lease() {
  if (!cached) {
    {
      std::lock_guard lock(batch.mutex);
      batch.owners.erase(key);
    }
    batch.changed.notify_all();
  }
}

void Engine::saveMemo(const QueryResult &result, bool loaded, bool pending) {
  // Even the signer can refetch checked payloads one at a time. Only
  // pending results may still be missing from the shared blob store.
  bool retain =
      loaded && (pending || memoPayloadBytes + result.bytes.size() <= MemoPayloadLimit);
  auto [it, added] = memo.try_emplace(
      result.identity,
      QueryResult{result.identity, result.inputs, result.output, {}, result.reusable}, false);
  if (retain && !it->second.loaded) {
    it->second.result.bytes = result.bytes;
    it->second.loaded = true;
    memoPayloadBytes += result.bytes.size();
  }
}

void Engine::remember(const QueryResult &result, bool loaded) {
  if (batch) {
    std::lock_guard lock(batch->mutex);
    batch->parent.saveMemo(result, loaded, false);
  } else {
    saveMemo(result, loaded, false);
  }
}

std::vector<QueryOutcome> Engine::runMany(std::span<const QueryRequest> requests,
                                          unsigned jobs) {
  if (!jobs || jobs > MaxJobs)
    throw Error("options", "jobs must be 1.." + std::to_string(MaxJobs));
  if (batch || !active.empty())
    throw Error("query_definition", "nested batches are not supported");
  started = true;
  std::vector<QueryOutcome> output(requests.size());
  std::atomic<size_t> next{0};
  auto evaluate = [&](Engine &worker) {
    for (;;) {
      auto index = next.fetch_add(1, std::memory_order_relaxed);
      if (index >= requests.size())
        break;
      const auto &request = requests[index];
      try {
        output[index].result = worker.run(request.name, request.id, request.parameters);
      } catch (...) {
        output[index].failure = std::current_exception();
      }
    }
  };
  Batch state(*this);
  if (jobs == 1 || requests.size() < 2) {
    batch = &state;
    evaluate(*this);
    batch = nullptr;
    state.finish();
    return output;
  }

  auto count = std::min<size_t>(jobs, requests.size());
  // Amortize opening one read-only WAL connection per worker on large
  // batches. Cache writes still go through the coordinator's connection.
  bool independent = mode != CacheMode::Disabled && requests.size() >= 128 * count;
  std::vector<std::unique_ptr<Store>> readers;
  std::vector<std::unique_ptr<Engine>> workers;
  for (size_t i = 0; i < count; ++i) {
    auto &reader = readers.emplace_back(independent ? Cache(store).reader() : nullptr);
    if (reader)
      event("cache_reader");
    auto &worker = workers.emplace_back(
        std::make_unique<Engine>(reader ? *reader : store, snapshot, mode, control));
    worker->definitions = definitions;
    for (const auto &[name, _] : definitions)
      worker->counters.try_emplace(name);
    worker->batch = &state;
  }
  try {
    std::vector<std::unique_ptr<WorkerThread>> threads;
    threads.reserve(workers.size());
    for (auto &worker : workers)
      threads.push_back(
          std::make_unique<WorkerThread>([&, engine = worker.get()] { evaluate(*engine); }));
  } catch (...) {
    // Thread creation failed. The remaining buffer has not been persisted.
    memo.clear();
    memoPayloadBytes = 0;
    throw;
  }
  for (const auto &worker : workers)
    includeStatistics(*worker);
  for (auto &[_, stats] : counters)
    std::sort(stats.executedNodes.begin(), stats.executedNodes.end());
  state.finish();
  return output;
}
} // namespace graphc
