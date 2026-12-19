#include "Reachability.h"
#include "graphc/Graph/Value.h"
#include <algorithm>
#include <limits>
#include <map>

namespace graphc::detail::finite {
namespace {
constexpr size_t Missing = std::numeric_limits<size_t>::max();
struct Search {
  const Network &net;
  std::vector<size_t> seen, parent;
  Search(const Network &g, const std::vector<size_t> &seeds, const std::vector<bool> &allowed)
      : net(g), parent(g.out.size(), Missing) {
    for (auto v : seeds)
      if (allowed[v] && parent[v] == Missing) {
        seen.push_back(v);
        parent[v] = g.arcs.size();
      }
    for (size_t i = 0; i < seen.size(); ++i)
      for (auto edge : g.out[seen[i]]) {
        auto v = g.arcs[edge].to;
        if (allowed[v] && parent[v] == Missing) {
          seen.push_back(v);
          parent[v] = edge;
        }
      }
  }
  size_t trace(size_t to, Walk &walk) const {
    if (parent.at(to) == Missing)
      throw Error("model", "no path to selected witness");
    auto start = walk.edges.size();
    while (parent[to] < net.arcs.size()) {
      auto edge = parent[to];
      walk.edges.push_back(edge);
      to = net.arcs[edge].from;
    }
    std::reverse(walk.edges.begin() + start, walk.edges.end());
    return to;
  }
};
} // namespace

void Network::add(size_t from, size_t to, size_t label) {
  out.at(from).push_back(arcs.size());
  in.at(to).push_back(arcs.size());
  arcs.push_back({from, to, label});
}
Walk Network::path(size_t state) const {
  Walk walk;
  Search(*this, {0}, std::vector<bool>(out.size(), true)).trace(state, walk);
  return walk;
}

std::optional<Walk> Network::lasso(const std::vector<bool> &allowed,
                                   const std::vector<size_t> &seeds,
                                   const std::set<size_t> &fair) const {
  // Iterative Kosaraju avoids native recursion in an adversarial long chain.
  size_t n = out.size();
  Search reach(*this, seeds, allowed);
  std::vector<bool> visited(n, false);
  std::vector<size_t> finish;
  for (auto root : reach.seen) {
    if (visited[root])
      continue;
    std::vector<std::pair<size_t, size_t>> stack{{root, 0}};
    visited[root] = true;
    while (!stack.empty()) {
      auto &[v, index] = stack.back();
      if (index == out[v].size()) {
        finish.push_back(v);
        stack.pop_back();
        continue;
      }
      auto next = arcs[out[v][index++]].to;
      if (!visited[next] && reach.parent[next] != Missing) {
        visited[next] = true;
        stack.emplace_back(next, 0);
      }
    }
  }
  std::vector<size_t> component(n, Missing);
  for (auto it = finish.rbegin(); it != finish.rend(); ++it) {
    auto root = *it;
    if (component[root] != Missing)
      continue;
    std::vector<size_t> members{root};
    component[root] = root;
    for (size_t i = 0; i < members.size(); ++i)
      for (auto edge : in[members[i]]) {
        auto v = arcs[edge].from;
        if (component[v] == Missing && reach.parent[v] != Missing) {
          component[v] = root;
          members.push_back(v);
        }
      }
    std::map<size_t, size_t> required;
    size_t first = Missing;
    for (auto v : members)
      for (auto edge : out[v]) {
        auto &arc = arcs[edge];
        if (component[arc.to] != root)
          continue;
        if (first == Missing)
          first = edge;
        if (fair.contains(arc.label))
          required.try_emplace(arc.label, edge);
      }
    // A singleton SCC without a self-loop has no infinite execution.
    if (first == Missing || required.size() != fair.size())
      continue;
    if (required.empty())
      required.emplace(arcs[first].label, first);
    std::vector<bool> inside(n, false);
    for (auto v : members)
      inside[v] = true;
    Walk suffix;
    auto seed = reach.trace(root, suffix);
    auto witness = path(seed);
    witness.trigger = witness.edges.size();
    witness.edges.insert(witness.edges.end(), suffix.edges.begin(), suffix.edges.end());
    witness.repeatFrom = witness.edges.size();
    size_t cursor = root;
    for (auto [label, edge] : required) {
      Search(*this, {cursor}, inside).trace(arcs[edge].from, witness);
      witness.edges.push_back(edge);
      cursor = arcs[edge].to;
    }
    Search(*this, {cursor}, inside).trace(root, witness);
    return witness;
  }
  return std::nullopt;
}
} // namespace graphc::detail::finite
