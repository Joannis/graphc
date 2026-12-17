#include "graphc/Packages/Manifest.h"
#include <algorithm>
#include <set>

namespace graphc::packages {
namespace {
using Candidates = std::map<std::string, std::vector<const Release *>, std::less<>>;

Candidates group(std::span<const Release> catalog) {
  if (catalog.size() > 4096)
    throw Error("limit", "trusted catalog exceeds 4096 releases");
  Candidates groups;
  for (const auto &item : catalog) {
    (void)Release::parse(item.value());
    groups[item.manifest.name].push_back(&item);
  }
  for (auto &[name, items] : groups) {
    std::sort(items.begin(), items.end(), [](auto *a, auto *b) {
      return a->manifest.version.precedence(b->manifest.version) > 0;
    });
    auto last = std::unique(items.begin(), items.end(), [&](auto *a, auto *b) {
      if (a->manifest.version.precedence(b->manifest.version) != 0)
        return false;
      if (a->digest != b->digest || a->manifest.value() != b->manifest.value())
        throw Error("package_conflict",
                    "ambiguous release for " + name + " " + a->manifest.version.str());
      return true;
    });
    items.erase(last, items.end());
  }
  return groups;
}

// Only push constraints on descent. A failed choice must leave no trace in
// other branches, including requirements on already selected dependencies.
class Solver {
  const Candidates &candidates;
  const Manifest &root;
  std::map<std::string, const Release *> chosen;
  std::set<NodeID> modules;
  std::map<std::string, std::vector<const Range *>> required;
  size_t work = 0;
  bool exceededSize = false;
  std::string reason;

  void step() {
    if (++work > 1'000'000)
      throw Error("limit", "dependency resolution work limit exceeded");
  }

  void push(const Manifest &manifest) {
    for (const auto &[name, constraint] : manifest.dependencies)
      required[name].push_back(&constraint);
  }
  void pop(const Manifest &manifest) {
    for (const auto &[name, constraint] : manifest.dependencies) {
      auto it = required.find(name);
      it->second.pop_back();
      if (it->second.empty())
        required.erase(it);
    }
  }

  bool compatible(const Manifest &manifest) {
    for (const auto *range : required.at(manifest.name)) {
      step();
      if (!range->matches(manifest.version))
        return false;
    }
    for (const auto &[name, constraint] : manifest.dependencies) {
      step();
      auto found = chosen.find(name);
      if (found != chosen.end() && !constraint.matches(found->second->manifest.version)) {
        reason = manifest.name + " requires " + name + " " + constraint.str();
        return false;
      }
    }
    if (modules.contains(*manifest.module)) {
      reason = "module UUID collision for " + manifest.name;
      return false;
    }
    // A new cycle must include the newly selected node.
    std::vector<const Manifest *> pending{&manifest};
    std::set<std::string_view> visited;
    while (!pending.empty()) {
      auto *current = pending.back();
      pending.pop_back();
      for (const auto &[name, range] : current->dependencies) {
        step();
        if (name == manifest.name || name == root.name) {
          reason = "cyclic dependency at " + name;
          return false;
        }
        auto it = chosen.find(name);
        if (it != chosen.end() && visited.insert(name).second)
          pending.push_back(&it->second->manifest);
      }
    }
    return true;
  }

  bool search() {
    // Direct dependencies have priority, then lexical order at each step.
    auto next = required.end();
    for (auto it = required.begin(); it != required.end(); ++it) {
      step();
      if (!chosen.contains(it->first)) {
        if (next == required.end())
          next = it;
        if (root.dependencies.contains(it->first)) {
          next = it;
          break;
        }
      }
    }
    if (next == required.end())
      return true;
    const auto &name = next->first;
    if (required.size() > 256) {
      // Another release may have a smaller dependency closure. Keep
      // searching, but do not claim unsatisfiability if we had to prune.
      exceededSize = true;
      return false;
    }
    reason = "no compatible trusted release of " + name + " for";
    for (const auto *constraint : next->second)
      reason += " " + constraint->str();
    auto options = candidates.find(name);
    if (options == candidates.end())
      return false;
    for (auto *release : options->second) {
      const auto &manifest = release->manifest;
      if (!compatible(manifest))
        continue;
      chosen.emplace(name, release);
      modules.insert(*manifest.module);
      push(manifest);
      if (search())
        return true;
      pop(manifest);
      modules.erase(*manifest.module);
      chosen.erase(name);
    }
    return false;
  }

public:
  Solver(const Candidates &candidates, const Manifest &root)
      : candidates(candidates), root(root) {}
  Lockfile solve() {
    push(root);
    if (root.module)
      modules.insert(*root.module);
    if (!search()) {
      if (exceededSize)
        throw Error("limit", "dependency resolution exceeds 256 packages");
      throw Error("resolution",
                  "unsatisfiable package requirements: " + reason.substr(0, 512));
    }
    Lockfile result{root, {}};
    for (const auto &[name, release] : chosen)
      result.packages.emplace(name, *release);
    result.validate();
    return result;
  }
};
} // namespace

void validateCatalog(std::span<const Release> catalog) { (void)group(catalog); }

Lockfile resolve(const Manifest &root, std::span<const Release> catalog,
                 const Lockfile *locked) {
  (void)Manifest::parse(root.value());
  auto candidates = group(catalog);
  if (!locked)
    return Solver(candidates, root).solve();
  locked->validate();
  if (root.value() != locked->root.value())
    throw Error("lockfile", "manifest does not match the reviewed lockfile");
  for (const auto &[name, selected] : locked->packages) {
    const auto &items = candidates[name];
    if (std::none_of(items.begin(), items.end(), [&](auto *item) {
          return item->digest == selected.digest &&
                 item->manifest.value() == selected.manifest.value();
        }))
      throw Error("lockfile", "locked package missing from trusted catalog: " + name);
  }
  return *locked;
}
} // namespace graphc::packages
