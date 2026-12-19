#include "graphc/Graph/Graph.h"
#include "Binding.h"
#include "Hasher.h"
#include "Operands.h"
#include "Pages.h"
#include "graphc/Graph/Expressions.h"
#include <algorithm>
#include <array>
#include <mutex>
#include <set>

namespace graphc {
namespace {
using namespace std::literals;
constexpr std::array Kinds = {"function"sv,  "type"sv,     "constant"sv, "operation"sv,
                              "interface"sv, "contract"sv, "test"sv,     "proof"sv,
                              "effect"sv,    "external"sv, "module"sv,   "environment"sv};
constexpr std::array Facets = {"implementation"sv, "interface"sv,  "contract"sv,
                               "effects"sv,        "layout"sv,     "abi"sv,
                               "resources"sv,      "environment"sv};

template <typename E, typename Names> std::string_view toName(E e, const Names &names) {
  if (static_cast<size_t>(e) >= names.size())
    throw Error("kind", "invalid kind");
  return names[static_cast<size_t>(e)];
}

template <typename E, typename Names> E fromName(std::string_view s, const Names &names) {
  auto it = std::find(names.begin(), names.end(), s);
  if (it == names.end())
    throw Error("kind", "unknown kind '" + std::string(s) + "'");
  return static_cast<E>(it - names.begin());
}

std::vector<Dependency> normalize(std::vector<Dependency> deps) {
  std::sort(deps.begin(), deps.end());
  deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
  return deps;
}

void append(std::string &out, const auto &id) {
  out.append(reinterpret_cast<const char *>(id.bytes.data()), id.bytes.size());
}

// Check annotations even when reading an archive without an authoring session.
void checkSites(const Value &body, size_t depth, size_t &remaining) {
  if (depth > MaxExpressionDepth || !remaining)
    throw Error("encoding", "expression IDs do not cover the function body");
  --remaining;
  detail::eachOperand(body, [&](const Value &child, size_t, std::string_view) {
    checkSites(child, depth + 1, remaining);
  });
}

Digest bindingChecksum(NodeID id, Digest revision, const Value &ids) {
  return hash("expression-bindings", encode(Array{1, id.str(), revision.hex(), ids}));
}
} // namespace

std::string_view name(NodeKind k) { return toName(k, Kinds); }
std::string_view name(DependencyKind k) { return toName(k, Facets); }
NodeKind nodeKind(std::string_view s) { return fromName<NodeKind>(s, Kinds); }
DependencyKind dependencyKind(std::string_view s) {
  return fromName<DependencyKind>(s, Facets);
}

Node::Node(NodeID id, NodeKind kind, Value payload, std::vector<Dependency> deps,
           Value metadata, std::vector<NodeID> sites)
    : id(id), kind(kind), payload(std::move(payload)),
      dependencies(normalize(std::move(deps))), metadata(std::move(metadata)),
      revision(seal()), expressionIDs(std::move(sites)) {
  if (expressionIDs.empty()) {
    extent += encode(this->metadata).size();
    return;
  }
  auto count = expressionIDs.size();
  if (kind != NodeKind::Function || count > MaxExpressionOperations ||
      std::set<NodeID>(expressionIDs.begin(), expressionIDs.end()).size() != count)
    throw Error("encoding", "invalid or duplicate expression IDs", id.str());
  if (detail::isInitialSequence(id, revision, expressionIDs))
    throw Error("encoding", "redundant expression bindings", id.str());
  checkSites(this->payload.at("body"), 0, count);
  if (count)
    throw Error("encoding", "surplus expression IDs", id.str());
  extent += encode(bindingData()).size();
}

Digest Node::seal() {
  payload.object();
  metadata.object();
  auto record = canonical();
  // Each GCV1 encoding is capped at 16 MiB.
  extent = static_cast<uint32_t>(record.size());
  return hash("revision", record);
}

std::string Node::canonical() const {
  Array edges;
  edges.reserve(dependencies.size());
  for (const auto &edge : dependencies)
    edges.emplace_back(Array{edge.target.str(), name(edge.kind)});
  return encode(Array{name(kind), payload, std::move(edges)});
}

Value Node::bindingData() const {
  if (expressionIDs.empty())
    return metadata;
  Array sites;
  sites.reserve(expressionIDs.size());
  for (auto site : expressionIDs)
    sites.emplace_back(site.str());
  Value ids = std::move(sites);
  auto checksum = bindingChecksum(id, revision, ids);
  return Array{1, metadata, std::move(ids), checksum.hex()};
}

detail::BindingData detail::readBinding(NodeID id, Digest revision, Value binding) try {
  if (std::holds_alternative<Object>(binding.data))
    return {std::move(binding), {}};
  auto *fields = std::get_if<Array>(&binding.data);
  if (!fields || fields->size() != 4 || (*fields)[0].integer() != 1)
    throw Error("encoding", "invalid binding data");
  auto &metadata = (*fields)[1];
  metadata.object();
  const auto &ids = (*fields)[2].array();
  if (ids.empty() || ids.size() > MaxExpressionOperations ||
      (*fields)[3].string() != bindingChecksum(id, revision, (*fields)[2]).hex())
    throw Error("encoding", "invalid expression bindings");
  std::vector<NodeID> sites;
  sites.reserve(ids.size());
  std::set<NodeID> unique;
  for (const auto &site : ids) {
    auto uid = NodeID::parse(site.string());
    if (!unique.insert(uid).second)
      throw Error("encoding", "duplicate expression ID");
    sites.push_back(uid);
  }
  if (isInitialSequence(id, revision, sites))
    throw Error("encoding", "redundant expression bindings");
  return {std::move(metadata), std::move(sites)};
} catch (const Error &error) {
  throw error.atNode(id.str());
}

Node Node::fromBytes(NodeID id, std::string_view bytes, Value binding) {
  auto value = decode(bytes);
  const auto &parts = value.array();
  if (parts.size() != 3)
    throw Error("encoding", "invalid node record", id.str());
  std::vector<Dependency> deps;
  for (const auto &entry : parts[2].array()) {
    const auto &edge = entry.array();
    if (edge.size() != 2)
      throw Error("encoding", "invalid edge", id.str());
    deps.push_back({NodeID::parse(edge[0].string()), dependencyKind(edge[1].string())});
    if (deps.size() > 1 && deps[deps.size() - 2] >= deps.back())
      throw Error("encoding", "noncanonical edge order", id.str());
  }
  auto kind = nodeKind(parts[0].string());
  if (std::holds_alternative<Object>(binding.data))
    return Node(id, kind, parts[1], std::move(deps), std::move(binding));
  auto note = detail::readBinding(id, hash("revision", bytes), std::move(binding));
  return Node(id, kind, parts[1], std::move(deps), std::move(note.metadata),
              std::move(note.expressionIDs));
}

Value Node::projection(DependencyKind facet) const {
  if (facet == DependencyKind::Implementation)
    return payload;
  Object fields;
  auto include = [&](std::string_view field) {
    if (auto *v = payload.find(field))
      fields.emplace(field, *v);
  };
  include(name(facet));
  if (kind == NodeKind::Function &&
      (facet == DependencyKind::ABI || facet == DependencyKind::Contract ||
       facet == DependencyKind::Effect)) {
    include("capabilities");
    include("failure");
  }
  if (facet == DependencyKind::ABI || facet == DependencyKind::Contract)
    include("interface");
  if (facet == DependencyKind::ABI) {
    if (kind == NodeKind::Function && payload.find("tasks"))
      fields["entry_only"] = true;
    include("layout");
    if (kind == NodeKind::Function)
      include("effects");
  }
  if (facet == DependencyKind::Resource && kind == NodeKind::Function) {
    include("tasks");
    include("inline");
  }
  if (facet == DependencyKind::Contract) {
    if (kind == NodeKind::Contract)
      include("subject");
    include("effects");
    include("resources");
  }
  return fields;
}

Digest Node::fingerprint(DependencyKind facet) const {
  if (facet == DependencyKind::Implementation)
    return revision;
  return hash("facet", encode(Array{name(kind), name(facet), projection(facet)}));
}

struct Snapshot::ReverseIndex {
  std::once_flag initialized;
  std::map<NodeID, std::vector<Dependency>> edges;
  std::mutex groupMutex;
  std::map<NodeKind, NodeSet> groups;
};

Snapshot::Snapshot(SnapshotID number, std::shared_ptr<const Bindings> bindings)
    : number(number), bindings(std::move(bindings)),
      reverseIndex(std::make_shared<ReverseIndex>()) {
  std::string entries;
  entries.reserve(nodes().size() * 48);
  for (const auto &[id, node] : nodes()) {
    for (const auto &edge : node->dependencies)
      if (!nodes().contains(edge.target))
        throw Error("dangling", "unresolved dependency " + edge.target.str(), id.str());
    append(entries, id);
    append(entries, node->revision);
  }
  content = hash("snapshot", entries);
}

Snapshot::Snapshot(SnapshotID number, std::shared_ptr<detail::Pages> data)
    : number(number), pages(std::move(data)), reverseIndex(std::make_shared<ReverseIndex>()),
      content(pages->digest()) {}

const Bindings &Snapshot::nodes() const { return pages ? pages->nodes() : *bindings; }
size_t Snapshot::size() const { return pages ? pages->size() : bindings->size(); }

std::vector<NodeID> Snapshot::select(std::initializer_list<NodeKind> kinds) const {
  if (pages)
    return pages->select(kinds);
  std::vector<NodeID> result;
  for (const auto &[id, node] : nodes())
    if (kinds.size() == 0 || std::find(kinds.begin(), kinds.end(), node->kind) != kinds.end())
      result.push_back(id);
  return result;
}

NodeSet Snapshot::group(NodeKind kind) const {
  std::lock_guard lock(reverseIndex->groupMutex);
  if (auto it = reverseIndex->groups.find(kind); it != reverseIndex->groups.end())
    return it->second;
  NodeSet result{};
  if (pages) {
    result = pages->group(kind);
  } else {
    detail::Hasher hasher("node-set");
    hasher.update(name(kind));
    std::string records;
    records.reserve(48 * 1024);
    for (const auto &[id, node] : nodes()) {
      if (node->kind != kind)
        continue;
      append(records, id);
      append(records, node->revision);
      if (++result.count % 1024 == 0) {
        hasher.update(records);
        records.clear();
      }
    }
    hasher.update(records);
    result.digest = hasher.finish();
  }
  return reverseIndex->groups.emplace(kind, result).first->second;
}

Snapshot Snapshot::subset(std::span<const NodeID> ids) const {
  auto selected = std::make_shared<Bindings>();
  // The aliasing pointers retain lazy pages without copying their payloads.
  if (pages) {
    for (auto id : ids)
      selected->try_emplace(id, pages, &at(id));
  } else {
    for (auto id : ids) {
      auto entry = bindings->find(id);
      if (entry == bindings->end())
        throw Error("missing_node", "unknown node", id.str());
      selected->insert(*entry);
    }
  }
  Snapshot subset(0, std::move(selected));
  if (number)
    subset.sourceCommit.emplace(number, content);
  else
    subset.sourceCommit = sourceCommit;
  return subset;
}

std::vector<NodeID> Snapshot::changesFrom(const Snapshot &before) const {
  if (pages && before.pages)
    return pages->changesFrom(*before.pages);
  std::vector<NodeID> ids;
  for (const auto &[id, previous] : before.nodes()) {
    auto *node = find(id);
    if (!node || node->revision != previous->revision ||
        node->metadata != previous->metadata ||
        node->expressionIDs != previous->expressionIDs)
      ids.push_back(id);
  }
  for (const auto &[id, node] : nodes())
    if (!before.find(id))
      ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  return ids;
}

std::optional<Digest> Snapshot::revisionOf(NodeID id) const {
  if (pages)
    return pages->revisionOf(id);
  if (auto *node = find(id))
    return node->revision;
  return {};
}

const Node *Snapshot::find(NodeID id) const {
  if (pages)
    return pages->find(id);
  auto it = nodes().find(id);
  return it == nodes().end() ? nullptr : it->second.get();
}
const Node &Snapshot::at(NodeID id) const {
  if (auto *node = find(id))
    return *node;
  throw Error("missing_node", "unknown node", id.str());
}
std::vector<Dependency> Snapshot::dependents(NodeID id) const { return incoming(id); }
const std::vector<Dependency> &Snapshot::incoming(NodeID id) const & {
  if (pages && !pages->ready())
    return pages->incoming(id);
  std::call_once(reverseIndex->initialized, [&] {
    std::map<NodeID, std::vector<Dependency>> edges;
    for (const auto &[other, node] : nodes())
      for (const auto &edge : node->dependencies)
        edges[edge.target].push_back({other, edge.kind});
    reverseIndex->edges = std::move(edges);
  });
  static const std::vector<Dependency> empty;
  const auto &edges = reverseIndex->edges;
  auto found = edges.find(id);
  return found == edges.end() ? empty : found->second;
}

// Iterative Kosaraju. Visit the transpose first to emit dependency components
// before their users. Sorted members give each SCC a traversal-independent key.
std::map<NodeID, Digest> Snapshot::resolved() const {
  using enum DependencyKind;
  // By-value layouts and typed constants can both have references to
  // shared types. The local facet identifies the descriptor as written.
  // Follow the group when there are links to resolve in this snapshot.
  std::set<Dependency> linked;
  for (const auto &[id, node] : nodes())
    if ((node->kind == NodeKind::Type || node->kind == NodeKind::Constant) &&
        std::any_of(node->dependencies.begin(), node->dependencies.end(),
                    [](Dependency edge) { return edge.kind == Layout; }))
      linked.insert({id, node->kind == NodeKind::Type ? Layout : Resource});
  auto transitive = [&](DependencyKind kind, NodeID target) {
    return kind == Implementation || linked.contains({target, kind});
  };
  std::vector<NodeID> order;
  std::set<NodeID> seen;
  for (const auto &[root, node] : nodes()) {
    if (!seen.insert(root).second)
      continue;
    std::vector<std::pair<NodeID, size_t>> stack{{root, 0}};
    while (!stack.empty()) {
      auto &[id, index] = stack.back();
      const auto &users = incoming(id);
      while (index < users.size() && !transitive(users[index].kind, id))
        ++index;
      if (index == users.size()) {
        order.push_back(id);
        stack.pop_back();
      } else {
        auto next = users[index++].target;
        if (seen.insert(next).second)
          stack.emplace_back(next, 0);
      }
    }
  }

  seen.clear();
  std::map<NodeID, Digest> result;
  while (!order.empty()) {
    auto root = order.back();
    order.pop_back();
    if (!seen.insert(root).second)
      continue;
    std::vector<NodeID> members{root};
    for (size_t i = 0; i < members.size(); ++i)
      for (auto edge : at(members[i]).dependencies)
        if (transitive(edge.kind, edge.target) && seen.insert(edge.target).second)
          members.push_back(edge.target);
    std::sort(members.begin(), members.end());
    std::string bytes;
    for (auto id : members) {
      const auto &node = at(id);
      append(bytes, id);
      append(bytes, node.revision);
      // The local revision encodes edge identities, kinds and order. The extra
      // hash keeps member records fixed-width even across different SCCs.
      std::string inputs;
      for (auto edge : node.dependencies) {
        if (!transitive(edge.kind, edge.target)) {
          inputs.push_back(1);
          append(inputs, at(edge.target).fingerprint(edge.kind));
        } else if (auto it = result.find(edge.target); it != result.end()) {
          inputs.push_back(edge.kind == Implementation ? 1 : 2);
          append(inputs, it->second);
        } else {
          inputs.push_back(0);
        }
      }
      append(bytes, hash("scc-inputs", inputs));
    }
    auto group = hash("scc", bytes);
    for (auto id : members) {
      std::string identity;
      append(identity, group);
      append(identity, id);
      result.emplace(id, hash("member", identity));
    }
  }
  return result;
}
} // namespace graphc
