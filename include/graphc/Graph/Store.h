#pragma once

#include "graphc/Graph/Graph.h"
#include <mutex>
#include <set>

namespace graphc {
namespace detail {
class Database;
class ResultIndex;
} // namespace detail
class Store;
class Cache;

struct BranchHead {
  std::string name;
  SnapshotID commit;
  Digest digest;
};

struct ClaimFence {
  NodeID id;
  std::string owner;
  NodeID token;
};

struct WorkClaim {
  ClaimFence fence;
  SnapshotID base;
  Digest revision;
  int64_t expiresAt;
};

struct RevisionChange {
  SnapshotID snapshot;
  std::optional<Digest> previous;
  std::optional<Digest> revision;
  bool metadataChanged;
  bool expressionsChanged = false;
};

class Transaction {
public:
  Transaction(const Transaction &) = delete;
  Transaction &operator=(const Transaction &) = delete;
  Transaction(Transaction &&) = default;
  const Snapshot &base() const { return original; }
  std::string_view branchName() const { return branch; }
  const Node *find(NodeID id) const;
  // An ordinary native function edit inherits identities from this draft.
  // Use putExact for a complete binding from another snapshot or an explicit
  // identity assignment (including a return to the implicit initial IDs).
  void put(Node node);
  void putExact(const Node &node);
  void erase(NodeID id);
  Transaction fork() const;
  Snapshot preview() const;
  Snapshot commit();
  Snapshot mergeBase(SnapshotID source) const;
  void recordMerge(SnapshotID source);
  void checkReviewedMerge() const;
  std::span<const SnapshotID> pendingMergeParents() const { return mergeParents; }
  const auto &reviewedMergeSources() const { return reviewedSources; }
  void recordReviewedMerge(std::string sourceBranch, SnapshotID source, bool recordParent);
  void attachClaims(std::vector<ClaimFence> claims);
  void checkClaims() const;

private:
  friend class Store;
  Transaction(Store &store, std::string branch, Snapshot snapshot);
  Bindings &write();
  Store &store;
  std::string branch;
  Snapshot original;
  std::shared_ptr<Bindings> staged;
  mutable std::optional<Snapshot> validated;
  std::vector<SnapshotID> mergeParents;
  std::map<std::string, SnapshotID, std::less<>> reviewedSources;
  std::optional<Snapshot> reviewedMerge;
  std::vector<ClaimFence> claims;
  bool closed = false;
};

// One connection per Store. Immutable paged snapshots may retain the connection
// for lazy reads after the Store goes out of scope.
class Store {
public:
  static constexpr int SchemaVersion = 8;
  explicit Store(const std::string &filename);
  ~Store();
  Store(const Store &) = delete;
  Store &operator=(const Store &) = delete;

  // Reopen this persistent graph without creating or migrating a store.
  std::unique_ptr<Store> openReadOnlyPeer() const;
  bool containsSnapshot(SnapshotID number) const;
  SnapshotID headID(std::string_view branch = "main") const;
  Snapshot head(std::string_view branch = "main") const;
  Snapshot snapshot(SnapshotID number) const;
  Transaction begin(std::string_view branch = "main");
  // A disposable overlay for checking prospective bindings on a pinned view.
  // Neither it nor a fork of it can be committed.
  Transaction scratch(Snapshot base);
  void branch(std::string_view name, SnapshotID from);
  std::vector<BranchHead> branches() const;
  std::vector<SnapshotID> history(std::string_view branch = "main") const;
  std::vector<SnapshotID> history(SnapshotID head) const;
  std::vector<RevisionChange> nodeHistory(SnapshotID head, NodeID id) const;
  std::optional<Snapshot> predecessor(const Snapshot &) const;
  Snapshot commonAncestor(SnapshotID left, SnapshotID right) const;
  std::vector<SnapshotID> mergeParents(SnapshotID snapshot) const;
  std::vector<Dependency> dependents(SnapshotID snapshot, NodeID id) const;

  Value acquireClaim(std::string_view branch, NodeID id, std::string_view owner,
                     SnapshotID base, std::string_view request, int64_t ttlMs);
  Value renewClaim(std::string_view branch, const ClaimFence &, std::string_view request,
                   int64_t ttlMs);
  Value releaseClaim(std::string_view branch, const ClaimFence &);
  std::vector<WorkClaim> workClaims(std::string_view branch, SnapshotID base) const;

  Digest putBlob(std::string_view bytes);
  std::string blob(Digest id) const;

private:
  friend class Transaction;
  friend class Cache;
  friend class CacheExchange;
  friend class detail::ResultIndex;
  explicit Store(std::unique_ptr<detail::Database> reader);
  std::shared_ptr<detail::Database> db;
  std::mutex &mutex;
  mutable std::optional<Snapshot> recent;
  mutable int64_t recentVersion = 0;
  Snapshot commit(const Transaction &tx);
  struct ClaimChanges {
    std::set<NodeID> subjects;
    std::map<NodeID, std::optional<Digest>> revisions;
    bool unscoped = false;
  };
  std::optional<ClaimChanges> claimChanges(const Transaction &) const;
  void requireClaims(const Transaction &, const std::optional<ClaimChanges> &) const;
  Snapshot commonAncestor(SnapshotID left, SnapshotID right,
                          std::span<const SnapshotID> merged) const;
  SnapshotID root(std::string_view branch) const;
};

} // namespace graphc
