#include "Internal.h"
#include <algorithm>

namespace graphc::packages {
namespace {
void preserve(const std::string &name, const Release &oldRelease, const Module &previous,
              const Release &release, const Module &current) {
  auto order = release.manifest.version.precedence(oldRelease.manifest.version);
  if (order < 0 || (order == 0 && release.digest != oldRelease.digest))
    throw Error("package_version",
                "downgrade or substitution of an existing release: " + name);
  if (oldRelease.manifest.transport != release.manifest.transport)
    throw Error("package_interface", "changed service transport trust boundary: " + name);
  if (oldRelease.manifest.native != release.manifest.native)
    throw Error("package_interface", "changed native trust boundary: " + name);
  if (oldRelease.manifest.module != release.manifest.module ||
      (previous.entry && previous.entry != current.entry))
    throw Error("package_interface", "changed public module or default entry: " + name);
  for (const auto &[label, descriptor] : previous.exports) {
    auto item = current.exports.find(label);
    if (item == current.exports.end() ||
        item->second.description() != descriptor.description())
      throw Error("package_interface", "removed or changed export " + name + "." + label,
                  descriptor.target.str());
  }
}

// Include unchanged callers across package boundaries. A layout or constant
// can change the typed body even when none of the function revisions moved.
std::map<NodeID, std::string> affected(const Snapshot &before, const Snapshot &after,
                                       const Installation &old, const Installation &next) {
  std::vector<NodeID> work;
  std::set<NodeID> changed;
  auto visit = [&](NodeID id) {
    if (old.owners.contains(id) && changed.insert(id).second)
      work.push_back(id);
  };
  for (const auto &[id, package] : old.owners)
    if (before.revisionOf(id) != after.revisionOf(id))
      visit(id);
  while (!work.empty()) {
    auto id = work.back();
    work.pop_back();
    for (auto edge : before.incoming(id))
      visit(edge.target);
  }
  std::map<NodeID, std::string> targets;
  for (const auto &[name, previous] : old.libraries) {
    if (!next.libraries.contains(name))
      continue;
    for (const auto &[label, descriptor] : previous.api.exports)
      if (changed.contains(descriptor.target))
        targets.emplace(descriptor.target, name + "." + label);
  }
  return targets;
}

Installation link(Transaction &candidate, const Snapshot &before, const Installation *old,
                  const Lockfile &lock, const ReadArtifact &read) {
  if (old) {
    if (lock.root.name != old->lock.root.name || lock.root.module != old->lock.root.module)
      throw Error("package_root", "cannot change the application name or module on upgrade");
    for (auto &[id, name] : old->owners)
      candidate.erase(id);
  }
  Installation next{lock, {}, {}};
  int version = internal::BaseSemantics;
  size_t remaining = MaxInstallationBytes;
  for (const auto &[name, selected] : lock.packages) {
    auto bytes = read(selected.digest);
    if (bytes.size() > remaining || bytes.size() > MaxArtifactBytes)
      throw Error("limit", "package or installation exceeds its byte limit");
    remaining -= bytes.size();
    if (hash("package-artifact/1", bytes) != selected.digest)
      throw Error("package_digest", "wrong artifact for " + name);
    auto bundle = internal::Bundle::read(bytes);
    version = std::max(version, bundle.semantics);
    if (bundle.release.manifest.value() != selected.manifest.value())
      throw Error("package_digest", "artifact manifest differs from lock for " + name);
    if (old && old->libraries.contains(name))
      preserve(name, old->lock.packages.at(name), old->libraries.at(name).api, selected,
               bundle.library.api);
    for (const auto &[id, node] : bundle.nodes) {
      if (before.find(id) &&
          (!old || !old->owners.contains(id) || old->owners.at(id) != name))
        throw Error("package_collision", "cannot overwrite another owner's UUID", id.str());
      internal::claim(next, name, id);
      candidate.putExact(*node);
    }
    next.libraries.emplace(name, std::move(bundle.library));
  }
  candidate.putExact(internal::receipt(next, version));
  return next;
}

Array changes(const Installation *old, const Lockfile &lock) {
  std::set<std::string> names;
  if (old)
    for (const auto &[name, item] : old->lock.packages)
      names.insert(name);
  for (const auto &[name, item] : lock.packages)
    names.insert(name);
  Array result;
  for (const auto &name : names) {
    auto *prior =
        old && old->lock.packages.contains(name) ? &old->lock.packages.at(name) : nullptr;
    auto *item = lock.packages.contains(name) ? &lock.packages.at(name) : nullptr;
    if (prior && item && item->digest == prior->digest)
      continue;
    result.emplace_back(
        Object{{"name", name},
               {"from", prior ? Value(prior->manifest.version.str()) : Value{}},
               {"to", item ? Value(item->manifest.version.str()) : Value{}}});
  }
  return result;
}
} // namespace

void internal::linkSource(Transaction &source, const Lockfile &lock,
                          const ReadArtifact &read) {
  lock.validate();
  auto empty = source.preview();
  if (empty.size() || !source.branchName().empty())
    throw Error("package_transaction", "expected an empty scratch source graph");
  link(source, empty, nullptr, lock, read);
}

Plan plan(Store &store, const Transaction &current, const Lockfile &lock,
          const ReadArtifact &read, const UpgradeOptions &options) {
  if (options.access != Access::Specification)
    throw Error("protected",
                "installing or upgrading packages requires specification access");
  lock.validate();
  auto before = current.preview();
  if (before.revisionOf(lockID()) != current.base().revisionOf(lockID()))
    throw Error("package_transaction",
                "a package transition is already staged in this draft");
  auto previous = installed(before);
  auto *old = previous ? &*previous : nullptr;
  auto candidate = std::make_unique<Transaction>(current.fork());
  auto next = link(*candidate, before, old, lock, read);
  auto after = candidate->preview();
  Object policy;
  options.policy.identify(policy);
  auto review =
      hash("package-review/1",
           encode(Array{current.branchName(), current.base().id(), before.digest().hex(),
                        after.digest().hex(), lock.digest().hex(), policy}));
  Object result{{"base", current.base().id()},
                {"before", before.digest().hex()},
                {"snapshot", after.digest().hex()},
                {"lock_digest", lock.digest().hex()},
                {"changes", changes(old, lock)},
                {"review", review.hex()},
                {"ok", false}};

  // Full verification includes installation integrity. Never accept imported
  // evidence, caller-provided assumptions or a partial check in its place.
  Engine engine(store, after, options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report = verify(engine, options.policy, options.jobs);
  result["verification"] = report.value(engine);
  if (!report.ok())
    return {nullptr, std::move(result), review};

  std::map<NodeID, std::string> targets;
  if (old)
    targets = affected(before, after, *old, next);
  if (targets.size() > 256)
    throw Error("limit", "at most 256 affected package exports per upgrade");
  EquivalenceChecker checker(store, before, after, {options.solver, options.cache});
  Array comparisons;
  bool ok = true;
  for (const auto &[id, label] : targets) {
    auto comparison = checker.compare(id, id);
    auto proof = comparison.value();
    proof["export"] = label;
    comparisons.emplace_back(std::move(proof));
    if (!comparison.proven()) {
      ok = false;
      break;
    }
  }
  result["compatibility"] = Object{{"ok", ok},
                                   {"affected", targets.size()},
                                   {"checked", comparisons.size()},
                                   {"comparisons", std::move(comparisons)},
                                   {"stats", checker.statistics()}};
  result["ok"] = ok;
  if (!ok)
    candidate.reset();
  return {std::move(candidate), std::move(result), review};
}
} // namespace graphc::packages
