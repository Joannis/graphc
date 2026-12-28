#pragma once

#include "graphc/Graph/Store.h"
#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <set>
#include <span>

namespace graphc {

// Both read-only modes prohibit executing query bodies. LookupOnly checks
// every transitive blob for signing. Inspect validates traces by fingerprint
// and only fetches the results a caller requests.
enum class CacheMode { Persistent, Disabled, LookupOnly, Inspect };

struct QueryStats {
  uint64_t executions = 0;
  uint64_t reused = 0;
  uint64_t memoryHits = 0;
  uint64_t validations = 0;
  uint64_t blobReads = 0;
  uint64_t fingerprintHits = 0;
  uint64_t unchangedOutputs = 0;
  uint64_t changedOutputs = 0;
  uint64_t failures = 0;
  uint64_t durationNanos = 0;
  std::vector<NodeID> executedNodes;
};

struct QueryResult {
  Digest identity;
  Digest inputs;
  Digest output;
  std::string bytes;
  bool reusable = false;
};

struct QueryRequest {
  std::string name;
  NodeID id;
  Value parameters{};
};

// A diagnostic view of a matching cache record or the most recent stale
// candidate. The payload itself is never part of this description.
struct QueryInspection {
  struct Record {
    Digest inputs, output;
    std::optional<Digest> worker;
    int64_t durationNanos;
    Array trace;
    size_t matched;
    bool current() const { return matched == trace.size(); }
  };
  Digest identity;
  std::string version;
  Value environment;
  std::optional<Record> record;
};

struct QueryOutcome {
  QueryResult result;
  std::exception_ptr failure;
  const QueryResult &get() const {
    if (failure)
      std::rethrow_exception(failure);
    return result;
  }
};

struct SemanticRead {
  NodeKind kind;
  const Value &payload;
  const std::vector<Dependency> &dependencies;
  Digest revision;
};

class Engine;

// Request-local control. Cancellation and elapsed deadlines can interrupt
// evaluation without entering query identities or persisted evidence.
struct InvocationControl {
  using Clock = std::chrono::steady_clock;
  const std::atomic<bool> *cancel = nullptr;
  Clock::time_point deadline = Clock::time_point::max();
  void check() const;
};

// Query bodies receive only tracked graph access. Inputs outside the graph
// must be declared in parameters or the registration's environment.
class Context {
public:
  Context(const Context &) = delete;
  SemanticRead read(NodeID);
  bool exists(NodeID);
  NodeKind kind(NodeID);
  Value facet(NodeID, DependencyKind);
  Digest resolved(NodeID);
  std::string query(std::string_view name, NodeID id, const Value &parameters = {});
  void nonReusable() { reusable = false; }
  void event(std::string_view event, uint64_t count = 1);
  const InvocationControl &invocation() const;

private:
  friend class Engine;
  explicit Context(Engine &engine) : engine(engine) {}
  const Node &require(NodeID);
  // An unsuccessful dependency probe may be consumed only by this
  // invocation of the caller, on its first matching child request.
  struct Probe {
    QueryRequest request;
    QueryOutcome observation;
  };
  std::unique_ptr<Probe> probe;
  Engine &engine;
  Array trace;
  bool reusable = true;
};

using QueryBody = std::function<std::string(Context &, NodeID, const Value &)>;

// One engine per immutable snapshot. Definitions freeze on the first run.
// Use separate engines for concurrent request evaluation.
class Engine {
public:
  Engine(Store &store, Snapshot snapshot, CacheMode mode = CacheMode::Persistent,
         InvocationControl control = {})
      : store(store), snapshot(std::move(snapshot)), mode(mode), control(control) {}
  Engine(const Engine &) = delete;
  void define(std::string name, std::string version, Value environment, QueryBody body);
  QueryResult run(std::string_view name, NodeID id, const Value &parameters = {});
  QueryInspection explain(std::string_view name, NodeID id, const Value &parameters = {});
  // Synchronous batch. Inputs and outputs have the same order. Concurrent
  // bodies must use immutable captures or synchronize their own state.
  static constexpr unsigned MaxJobs = 16;
  // Allows a proof, one contract per live function and a type check.
  static constexpr unsigned MaxActiveQueries = 264;
  std::vector<QueryOutcome> runMany(std::span<const QueryRequest> requests, unsigned jobs);
  // Aggregate work on disposable overlays or batch readers. Never import
  // memo entries or take a query result as evidence on a different view.
  void includeStatistics(const Engine &other);
  const QueryStats &stats(std::string_view name) const;
  const auto &statistics() const { return counters; }
  uint64_t events(std::string_view event) const;
  void event(std::string_view event, uint64_t count = 1) {
    eventsByName[std::string(event)] += count;
  }
  const Snapshot &view() const { return snapshot; }
  CacheMode cacheMode() const { return mode; }
  const InvocationControl &invocation() const { return control; }
  bool readOnly() const {
    return mode == CacheMode::LookupOnly || mode == CacheMode::Inspect;
  }

private:
  friend class Context;
  friend class CacheExchange;
  friend class detail::ResultIndex;
  std::map<std::string, Digest, std::less<>> indexRecipes;
  struct Definition {
    std::string version;
    Value environment;
    QueryBody body;
  };
  Store &store;
  Snapshot snapshot;
  CacheMode mode;
  InvocationControl control;
  bool started = false;
  std::map<std::string, Definition, std::less<>> definitions;
  std::map<std::string, QueryStats, std::less<>> counters;
  std::map<std::string, uint64_t, std::less<>> eventsByName;
  // Internal trace replay can stop at an output digest. Public callers and
  // query bodies must always get fully materialized, digest-checked bytes.
  struct MemoEntry {
    QueryResult result;
    bool loaded;
    MemoEntry copyFor(bool needBytes) const {
      if (needBytes || !loaded)
        return *this;
      return {{result.identity, result.inputs, result.output, {}, result.reusable}, false};
    }
  };
  std::map<Digest, MemoEntry> memo;
  // Persisted outputs can be fetched on demand. Retain all fingerprints
  // but bound the duplicate bytes held by a long compilation batch.
  static constexpr size_t MemoPayloadLimit = 32 * 1024 * 1024;
  size_t memoPayloadBytes = 0;
  std::set<Digest> active;
  std::optional<std::map<NodeID, Digest>> groups;
  struct Batch;
  Batch *batch = nullptr;
  void remember(const QueryResult &, bool loaded = true);
  void saveMemo(const QueryResult &, bool loaded, bool pending);
  struct Validation;
  QueryResult evaluate(std::string_view name, NodeID id, const Value &parameters,
                       bool needBytes, QueryInspection *inspection = nullptr,
                       Validation *validation = nullptr);
  Digest resolved(NodeID id);
  size_t matchingPrefix(const Array &trace, Context &context, Validation *validation);
};

} // namespace graphc
