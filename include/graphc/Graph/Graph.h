#pragma once

#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <memory>
#include <optional>
#include <span>

namespace graphc {
namespace detail {
class Pages;
}

enum class NodeKind : uint8_t {
  Function,
  Type,
  Constant,
  Operation,
  Interface,
  Contract,
  Test,
  Proof,
  Effect,
  External,
  Module,
  Environment
};
enum class DependencyKind : uint8_t {
  Implementation,
  Interface,
  Contract,
  Effect,
  Layout,
  ABI,
  Resource,
  Environment
};
std::string_view name(NodeKind);
std::string_view name(DependencyKind);
NodeKind nodeKind(std::string_view);
DependencyKind dependencyKind(std::string_view);

struct Dependency {
  NodeID target;
  DependencyKind kind;
  auto operator<=>(const Dependency &) const = default;
};

class Node {
public:
  const NodeID id;
  const NodeKind kind;

private:
  // Set once while hashing the immutable revision. Excluded from identity.
  uint32_t extent = 0;
  Digest seal();

public:
  const Value payload;
  const std::vector<Dependency> dependencies;
  const Value metadata;
  const Digest revision;
  // Nonsemantic binding data in source preorder. Empty means the deterministic
  // initial assignment. Use expressionIDs(node) to resolve it in either case.
  const std::vector<NodeID> expressionIDs;

  Node(NodeID id, NodeKind kind, Value payload, std::vector<Dependency> deps = {},
       Value metadata = Object{}, std::vector<NodeID> expressionIDs = {});
  // Combined GCV1 size of the semantic record and binding, before deduplication.
  size_t encodedBytes() const { return extent; }
  std::string canonical() const;
  Value bindingData() const;
  static Node fromBytes(NodeID id, std::string_view bytes, Value binding);
  Value projection(DependencyKind) const;
  Digest fingerprint(DependencyKind) const;
};

using SnapshotID = int64_t;
using Bindings = std::map<NodeID, std::shared_ptr<const Node>>;

struct NodeSet {
  Digest digest;
  size_t count;
};

enum class SearchMode { Text, Name, ID };
struct SearchOptions {
  SearchMode mode = SearchMode::Text;
  std::optional<NodeKind> kind{};
  size_t offset = 0, limit = 25;
};
struct SearchPage {
  size_t total = 0;
  std::vector<NodeID> ids;
  bool operator==(const SearchPage &) const = default;
};

class Snapshot {
public:
  SnapshotID id() const { return number; }
  Digest digest() const { return content; }
  // Iterating the complete map materializes all node payloads.
  const Bindings &nodes() const;
  size_t size() const;
  // An empty filter selects every UUID without decoding payloads.
  std::vector<NodeID> select(std::initializer_list<NodeKind> kinds = {}) const;
  // Match a display-name substring or canonical UUID prefix. Name mode
  // requires exact names. ID mode considers only UUID prefixes.
  SearchPage search(std::string_view text, SearchOptions options = {}) const;
  // Semantic identity of one kind's sorted UUID and revision pairs.
  NodeSet group(NodeKind kind) const;
  // A detached view of exactly these bindings. Reject missing or dangling
  // references even when their targets exist in the enclosing snapshot.
  Snapshot subset(std::span<const NodeID> ids) const;
  // Sorted IDs of differing bindings, including metadata and removals.
  std::vector<NodeID> changesFrom(const Snapshot &before) const;
  // Check a binding without materializing its payload or metadata.
  std::optional<Digest> revisionOf(NodeID id) const;
  const Node &at(NodeID id) const;
  const Node *find(NodeID id) const;
  std::vector<Dependency> dependents(NodeID id) const;
  const std::vector<Dependency> &incoming(NodeID id) const &;
  const std::vector<Dependency> &incoming(NodeID id) const && = delete;
  // Transitive implementation identity, including terminal reads of other facets.
  // Recursive groups are hashed together. This operation never recurses on the C++ stack.
  std::map<NodeID, Digest> resolved() const;

private:
  friend class Store;
  friend class Transaction;
  friend class CacheExchange;
  // Populated only by projecting an immutable committed snapshot.
  std::optional<std::pair<SnapshotID, Digest>> sourceCommit;
  Snapshot(SnapshotID number, std::shared_ptr<const Bindings> bindings);
  Snapshot(SnapshotID number, std::shared_ptr<detail::Pages> pages);
  SnapshotID number;
  std::shared_ptr<const Bindings> bindings;
  std::shared_ptr<detail::Pages> pages;
  std::shared_ptr<const Snapshot> draftBase;
  struct ReverseIndex;
  std::shared_ptr<ReverseIndex> reverseIndex;
  Digest content;
};

} // namespace graphc
