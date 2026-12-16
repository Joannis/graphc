#pragma once

#include "graphc/Graph/Graph.h"
#include <mutex>

namespace graphc {
namespace detail {
class Database;
}
class Store;
class Cache;

struct BranchHead {
  std::string name;
  SnapshotID commit;
  Digest digest;
};

struct RevisionChange {
  SnapshotID snapshot;
  std::optional<Digest> previous;
  std::optional<Digest> revision;
  bool metadataChanged;
};

class Transaction {
public:
  Transaction(const Transaction &) = delete;
  Transaction &operator=(const Transaction &) = delete;
  Transaction(Transaction &&) = default;
  const Snapshot &base() const { return original; }
  const Node *find(NodeID id) const;
  void put(Node node);
  void erase(NodeID id);
  Transaction fork() const;
  Snapshot preview() const;
  Snapshot commit();

private:
  friend class Store;
  Transaction(Store &store, std::string branch, Snapshot snapshot);
  Bindings &write();
  Store &store;
  std::string branch;
  Snapshot original;
  std::shared_ptr<Bindings> staged;
  mutable std::optional<Snapshot> validated;
  bool closed = false;
};

// One connection per Store. Immutable paged snapshots may retain the connection
// for lazy reads after the Store goes out of scope.
class Store {
public:
  explicit Store(const std::string &filename);
  ~Store();
  Store(const Store &) = delete;
  Store &operator=(const Store &) = delete;

  SnapshotID headID(std::string_view branch = "main") const;
  Snapshot head(std::string_view branch = "main") const;
  Snapshot snapshot(SnapshotID number) const;
  Transaction begin(std::string_view branch = "main");
  void branch(std::string_view name, SnapshotID from);
  std::vector<BranchHead> branches() const;
  std::vector<SnapshotID> history(std::string_view branch = "main") const;
  std::vector<SnapshotID> history(SnapshotID head) const;
  std::vector<RevisionChange> nodeHistory(SnapshotID head, NodeID id) const;
  Snapshot commonAncestor(SnapshotID left, SnapshotID right) const;
  std::vector<Dependency> dependents(SnapshotID snapshot, NodeID id) const;

  Digest putBlob(std::string_view bytes);
  std::string blob(Digest id) const;

private:
  friend class Transaction;
  friend class Cache;
  friend class CacheExchange;
  explicit Store(std::unique_ptr<detail::Database> reader);
  std::shared_ptr<detail::Database> db;
  std::mutex &mutex;
  mutable std::optional<Snapshot> recent;
  mutable int64_t recentVersion = 0;
  Snapshot commit(const Transaction &tx);
  SnapshotID root(std::string_view branch) const;
};

} // namespace graphc
