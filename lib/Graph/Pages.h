#pragma once
#include "Database.h"
#include "graphc/Graph/Graph.h"
#include <atomic>
#include <set>

namespace graphc::detail {
class Search;

// A directory of immutable, sorted binding pages. Only UUIDs, revisions and
// kinds are needed for routing. Payloads and metadata are checked on demand.
// The database mutex protects the two append-only caches until materialization.
class Pages {
public:
  static constexpr size_t Capacity = 1024;
  using Note = std::pair<Digest, std::string>;

  // Called with the connection lock held.
  static std::shared_ptr<Pages> read(const std::shared_ptr<Database> &, SnapshotID);
  static std::shared_ptr<Pages> pack(const std::shared_ptr<Database> &, const Bindings &);
  static std::optional<Note> historical(Database &, std::string_view page, NodeID);
  void persist(SnapshotID) const;

  std::shared_ptr<Pages> edit(const Bindings &delta) const;
  std::optional<Digest> revisionOf(NodeID id) const;
  const Node *find(NodeID id) const;
  const Bindings &nodes() const;
  bool ready() const { return complete.load(std::memory_order_acquire); }
  const std::vector<Dependency> &incoming(NodeID id) const;
  std::vector<NodeID> changesFrom(const Pages &) const;
  std::vector<NodeID> select(std::initializer_list<NodeKind>) const;
  void search(Search &) const;
  NodeSet group(NodeKind) const;
  Digest digest() const { return content; }
  size_t size() const { return count; }

private:
  struct Page;
  struct Writer;
  struct Location;
  explicit Pages(std::shared_ptr<Database> db) : db(std::move(db)) {}
  void finish();
  Location lookup(NodeID id) const;
  const Node *load(Location) const;
  std::optional<Note> binding(NodeID id) const;

  std::shared_ptr<Database> db;
  std::map<NodeID, std::shared_ptr<Page>> directory;
  std::vector<std::shared_ptr<Page>> fresh;
  std::map<NodeID, std::vector<Dependency>> additions;
  Digest content;
  size_t count = 0;
  mutable Bindings cache;
  mutable std::atomic<bool> complete{false};
  mutable std::map<NodeID, std::vector<Dependency>> reverse;
};

} // namespace graphc::detail
