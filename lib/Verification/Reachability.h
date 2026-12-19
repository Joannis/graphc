#pragma once
#include <cstddef>
#include <optional>
#include <set>
#include <vector>

namespace graphc::detail::finite {
struct Arc {
  size_t from, to, label;
};
struct Walk {
  std::vector<size_t> edges;
  std::optional<size_t> repeatFrom{}, trigger{};
};
// Vertices are reachable from vertex zero. Edges retain insertion order
// for stable shortest prefixes and reproducible liveness witnesses.
struct Network {
  std::vector<Arc> arcs;
  std::vector<std::vector<size_t>> out, in;
  explicit Network(size_t states) : out(states), in(states) {}
  void add(size_t from, size_t to, size_t label);
  Walk path(size_t state) const;
  // Find an infinite suffix starting at any seed, entirely inside 'allowed'
  // and taking every required edge label infinitely often.
  std::optional<Walk> lasso(const std::vector<bool> &allowed,
                            const std::vector<size_t> &seeds,
                            const std::set<size_t> &fair) const;
};
} // namespace graphc::detail::finite
