#include "../Packages/Internal.h"
#include "Internal.h"
#include "Standard.h"
#include "WorkspaceFiles.h"
#include "graphc/API/JSON.h"
#include <algorithm>

namespace graphc::api {
namespace {
using namespace packages;
using namespace workspace_graph;
using Members = std::map<std::string, Member, std::less<>>;

struct Counts {
  Object data;
  void add(const Value &verification) {
    for (const auto &[name, count] : verification.at("stats").object()) {
      auto [it, unused] = data.try_emplace(name, 0);
      it->second = it->second.unsignedInteger() + count.unsignedInteger();
    }
  }
};

Object verifyGraph(Store &store, Snapshot graph, const SessionOptions &options,
                   const EvidencePolicy &policy, Counts &counts) {
  Engine engine(store, std::move(graph), options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report = verify(engine, policy, options.jobs);
  auto summary = report.value(engine);
  counts.add(summary);
  if (!report.ok()) {
    auto result = summary.object();
    boundReport(result, Object{});
    return result;
  }
  return Object{{"ok", true},
                {"snapshot", summary.at("snapshot")},
                {"checked", summary.at("checked")},
                {"obligations", summary.at("obligations")},
                {"stats", summary.at("stats")}};
}

Array delta(const Lockfile *previous, const Lockfile &lock, bool scoped) {
  std::set<std::string> names;
  // A scoped check builds a subset. It cannot infer removals from the
  // workspace, including packages required by other consumers.
  if (previous && !scoped)
    for (auto &[name, item] : previous->packages)
      names.insert(name);
  for (auto &[name, item] : lock.packages)
    names.insert(name);
  auto describe = [](const Release *r) -> Value {
    if (!r)
      return {};
    return Object{{"version", r->manifest.version.str()}, {"digest", r->digest.hex()}};
  };
  Array changes;
  for (auto &name : names) {
    auto *old = previous && previous->packages.contains(name) ? &previous->packages.at(name)
                                                              : nullptr;
    auto *next = lock.packages.contains(name) ? &lock.packages.at(name) : nullptr;
    if (old && next && old->digest == next->digest)
      continue;
    auto boundary = [](const Release *r) -> Value {
      if (!r)
        return {};
      return r->manifest.native.isNull() ? r->manifest.transport : r->manifest.native;
    };
    changes.emplace_back(Object{{"name", name},
                                {"from", describe(old)},
                                {"to", describe(next)},
                                {"trust_changed", boundary(old) != boundary(next)}});
  }
  return changes;
}

Value dependencyEdit(Files &files, Project &project, Members &members, const Value &request,
                     bool add) {
  auto name = text(request, "dependency");
  auto member = text(request, "member");
  if (name.empty()) {
    if (add || request.find("member") || request.find("range") || request.find("dependency"))
      throw Error("field", "select a dependency to edit its range");
    return {};
  }
  auto &root = project.root;
  Manifest *target = &root;
  if (request.find("member")) {
    if (!members.contains(member))
      throw Error("workspace", "unknown workspace member " + member);
    target = &members.at(member).manifest;
  } else if (project.members.contains(name)) {
    throw Error("workspace",
                "local members are already direct dependencies, select a consuming member");
  }
  auto it = target->dependencies.find(name);
  if (add && it != target->dependencies.end())
    throw Error("exists", "dependency already present, use package upgrade");
  if (!add && it == target->dependencies.end())
    throw Error("workspace", "dependency is not declared, use package add");
  auto proposed = text(request, "range", add ? "*" : it->second.str());
  Value previous = add ? Value{} : Value(it->second.str());
  if (previous != proposed) {
    target->dependencies.insert_or_assign(name, Range::parse(proposed));
    (void)Manifest::parse(target->value());
    if (target == &root) {
      auto next = project.value();
      (void)Project::parse(next);
      files.change(Descriptor, next);
    } else {
      files.change(fs::path(member) / "package.json", target->value());
    }
  }
  return Object{
      {"consumer", target->name}, {"dependency", name}, {"from", previous}, {"to", proposed}};
}

struct Build {
  const SessionOptions &options;
  Files &files;
  Store &cache;
  const Lockfile *pins;
  Project project;
  Members members;
  std::map<Digest, Artifact> artifacts;
  Counts counts;
  Array summaries;
  Object adapters;
  // Absent keeps all external pins. The empty string refreshes every pin.
  std::optional<std::string> upgrade;
  std::string selection;

  Build(const SessionOptions &options, Files &files, Store &cache, const Lockfile *pins,
        Project project, std::optional<std::string> upgrade, std::string selection)
      : options(options), files(files), cache(cache), pins(pins), project(std::move(project)),
        upgrade(std::move(upgrade)), selection(std::move(selection)) {}

  std::string read(Digest digest) const {
    if (auto it = artifacts.find(digest); it != artifacts.end())
      return it->second.bytes;
    if (options.sources)
      return options.sources->read(digest);
    throw Error("package_source", "missing selected workspace artifact");
  }

  void load(const std::string &name) {
    if (members.contains(name))
      return;
    if (!project.members.contains(name))
      throw Error("workspace", "unknown workspace member " + name);
    auto &m = members.emplace(name, files.load(name)).first->second;
    if (!m.adapter.isNull())
      adapters.emplace(name, m.adapter);
    for (auto &[dep, range] : m.manifest.dependencies)
      if (project.members.contains(dep))
        load(dep);
  }

  // First solve the complete manifest graph. Local placeholders are private
  // to the solver and are replaced by actual verified releases before linking.
  Lockfile select() {
    auto root = project.root;
    if (!selection.empty())
      root.dependencies.clear();
    std::vector<Release> choices;
    for (const auto &[name, item] : members) {
      auto &m = item.manifest;
      if (selection.empty() || selection == name)
        root.dependencies.emplace(name, Range::parse(m.version.str()));
      choices.push_back({m, hash("workspace-manifest/1", encode(m.value()))});
    }
    auto include = [&](const Release &r) {
      auto &name = r.manifest.name;
      if (pins && (!upgrade || (!upgrade->empty() && *upgrade != name))) {
        auto pin = pins->packages.find(name);
        if (pin != pins->packages.end() && pin->second.digest != r.digest)
          return;
      }
      choices.push_back(r);
    };
    for (const auto &[digest, artifact] : artifacts)
      include(artifact.release);
    if (options.sources)
      for (const auto &release : options.sources->catalog())
        if (!project.members.contains(release.manifest.name) &&
            !(project.standard && release.manifest.name.starts_with("std.")))
          include(release);
    return resolve(Manifest::parse(root.value()), choices);
  }

  Object standardPackages() {
    auto imports = project.root;
    imports.dependencies.clear();
    std::set<std::string> needed;
    auto require = [&](const Manifest &m) {
      for (auto &[name, range] : m.dependencies)
        if (name.starts_with("std."))
          imports.dependencies.try_emplace(name, range);
        else if (!members.contains(name))
          needed.insert(name);
    };
    if (selection.empty())
      require(project.root);
    for (const auto &[name, member] : members)
      require(member.manifest);
    // A selected local index can itself depend on bundled packages.
    if (options.sources && !needed.empty()) {
      std::multimap<std::string, const Manifest *> index;
      for (const auto &release : options.sources->catalog())
        index.emplace(release.manifest.name, &release.manifest);
      std::set<std::string> seen;
      while (!needed.empty()) {
        auto name = needed.extract(needed.begin()).value();
        if (!seen.insert(name).second)
          continue;
        auto [start, end] = index.equal_range(name);
        for (auto it = start; it != end; ++it)
          require(*it->second);
      }
    }
    if (imports.dependencies.empty())
      return Object{{"ok", true}};
    std::vector<Artifact> standardItems;
    auto result = standard::build(cache, options, standardItems, &imports);
    if (!result.at("ok").boolean())
      return result.object();
    for (const auto &row : result.at("releases").array()) {
      if (auto *deps = row.find("dependencies"))
        counts.add(*deps);
      counts.add(row.at("verification"));
    }
    for (auto &item : standardItems)
      artifacts.emplace(item.release.digest, std::move(item));
    return Object{{"ok", true}};
  }

  Object assemblePackages(Lockfile &solution, bool verbose) {
    std::vector<Release> catalog;
    std::set<std::string> done;
    for (const auto &[name, r] : solution.packages)
      if (!members.contains(name))
        catalog.push_back(r);
    while (done.size() < members.size()) {
      size_t previous = done.size();
      for (auto &[name, item] : members) {
        auto &m = item.manifest;
        if (done.contains(name) || std::ranges::any_of(m.dependencies, [&](auto &entry) {
              return members.contains(entry.first) && !done.contains(entry.first);
            }))
          continue;
        auto tx = cache.scratch(cache.head());
        if (!m.dependencies.empty())
          packages::internal::linkSource(tx, resolve(m, catalog),
                                         [&](Digest d) { return read(d); });
        auto module = assemble(tx, item);
        auto snapshot = tx.preview();
        auto summary = verifyGraph(cache, snapshot, options, Policy::Tested, counts);
        summary["name"] = name;
        if (!summary.at("ok").boolean())
          return summary;
        auto artifact = pack(snapshot, m);
        auto &release = artifact.release;
        solution.packages.at(name) = release;
        catalog.push_back(release);
        summary["version"] = m.version.str();
        summary["digest"] = release.digest.hex();
        summary["bytes"] = artifact.bytes.size();
        summary["exports"] = module.exports.size();
        if (verbose) {
          summary["interface"] = module.payload().at("interface");
          summary["manifest"] = m.value();
        }
        summaries.emplace_back(std::move(summary));
        artifacts.emplace(release.digest, std::move(artifact));
        done.insert(name);
      }
      if (previous == done.size())
        throw Error("package_cycle", "no acyclic workspace build order");
    }
    solution.validate();
    // Validate the combined import graph as well. A package that verifies
    // alone may still collide with another member or break a root pin.
    auto root = cache.scratch(cache.head());
    packages::internal::linkSource(root, solution, [&](Digest d) { return read(d); });
    auto snapshot = root.preview();
    auto report = verifyGraph(cache, snapshot, options, Policy::Tested, counts);
    if (report.at("ok").boolean() &&
        options.policy.value() != EvidencePolicy(Policy::Default).value() &&
        options.policy.value() != EvidencePolicy(Policy::Tested).value())
      report = verifyGraph(cache, snapshot, options, options.policy, counts);
    return report;
  }

  Value catalog(const Lockfile &solution) {
    std::vector<Artifact> selected;
    for (const auto &[name, r] : solution.packages)
      selected.push_back({r, read(r.digest)});
    auto dir = files.output / "catalog";
    return storeCatalog(dir, selected).config(fs::canonical(dir));
  }
};

Object trust(const Lockfile &solution) {
  Object result;
  for (const auto &[name, item] : solution.packages) {
    auto &m = item.manifest;
    auto &contract = m.native.isNull() ? m.transport : m.native;
    if (contract.isNull())
      continue;
    Object summary{{"abi", contract.at("abi")},
                   {"library", contract.at("library")},
                   {"version", contract.at("version")},
                   {"targets", contract.at("targets")},
                   {"assumptions", contract.at("assumptions")}};
    if (auto *options = contract.find("options"))
      summary["options"] = *options;
    if (auto *ops = contract.find("operations"))
      summary["operations"] = ops->object().size();
    else
      summary["capability"] = contract.at("capability");
    result[name] = std::move(summary);
  }
  return result;
}
} // namespace

Value workspace(std::string_view op, const SessionOptions &options, const Value &args) try {
  if (!options.workspace)
    throw Error("workspace", "use graphc package or start graph-mcp in a project directory");
  bool init = op == "graph.package_init", build = op == "graph.package_build",
       audit = op == "graph.package_audit", add = op == "graph.package_add",
       upgrade = op == "graph.package_upgrade", edit = add || upgrade,
       publish = build || (edit && args.find("if_review"));
  if ((init || publish) && options.access != Access::Specification)
    throw Error("protected",
                "writing workspace sources, locks or catalogs requires specification access");
  Files files(*options.workspace);
  if (init)
    return files.initialize(args.at("name").string(), text(args, "version", "0.1.0"));
  auto descriptor = files.document(Descriptor);
  if (!descriptor)
    throw Error("workspace", "no graphc.workspace.json, start with graphc package init NAME");
  auto project = Project::parse(*descriptor);
  std::optional<Lockfile> pins;
  if (auto lock = files.document(Pins)) {
    pins = Lockfile::parse(*lock);
    if (pins->root.name != project.root.name || pins->root.module)
      throw Error("lockfile", "existing workspace lock belongs to a different root");
  }
  bool locked = flag(args, "locked") || audit;
  if (locked && !pins)
    throw Error("lockfile", "missing graphc.workspace.lock, run package build");
  auto cache = files.cache(options.cache);
  auto selection = edit ? "" : text(args, "member");
  if (!edit && args.find("member") && selection.empty())
    throw Error("workspace", "expected a nonempty member name");
  Build run(options, files, *cache, pins ? &*pins : nullptr, std::move(project),
            upgrade ? std::optional{text(args, "dependency")} : std::nullopt, selection);
  if (selection.empty()) {
    for (const auto &member : run.project.members)
      run.load(member);
  } else
    run.load(selection);
  Value change;
  if (edit)
    change = dependencyEdit(files, run.project, run.members, args, add);
  if (run.project.standard) {
    auto built = run.standardPackages();
    if (!built.at("ok").boolean())
      return built;
  }
  auto solution = run.select();
  auto result = run.assemblePackages(solution, flag(args, "verbose"));
  if (!result.at("ok").boolean())
    return result;
  auto digest = solution.digest();
  auto input = files.identity();
  Object policy;
  options.policy.identify(policy);
  auto purpose = op == "graph.package_preview" && selection.empty()
                     ? std::string_view("graph.package_build")
                     : op;
  auto review = hash("workspace-review/1",
                     encode(Array{purpose, input.hex(), change, digest.hex(), policy,
                                  options.target.identity(), options.runner.identity(),
                                  options.runner.timeout.count(), options.solver.timeoutMs,
                                  options.solver.resourceLimit, run.adapters}));
  if (auto *pin = args.find("if_review"); pin && Digest::parse(pin->string()) != review)
    throw Error("conflict", "workspace inputs, policy or proposed resolution changed");
  auto changes = delta(run.pins, solution, !selection.empty());
  bool same = pins && (selection.empty() ? digest == pins->digest() : changes.empty());
  if (locked && !same)
    throw Error("lockfile", "verified workspace differs from graphc.workspace.lock");
  auto sources = files.output / "sources.json";
  if (audit)
    files.audit(solution);
  result["stats"] = std::move(run.counts.data);
  result["members"] = std::move(run.summaries);
  result["packages"] = solution.packages.size();
  result["lock_digest"] = digest.hex();
  result["written"] = publish;
  result["unchanged"] = same;
  result["review"] = review.hex();
  result["changes"] = std::move(changes);
  if (!selection.empty())
    result["scope"] = selection;
  result["trust"] = trust(solution);
  result["adapters"] = std::move(run.adapters);
  if (publish || audit)
    result["sources"] = sources.string();
  if (edit)
    result["dependency"] = std::move(change);
  if (flag(args, "include_lock"))
    result["lock"] = solution.value();
  // The MCP transport has the same 1 MiB response limit. Never report a
  // size error after applying a reviewed source edit.
  if (json(result).size() > 1024 * 1024)
    throw Error("limit", "workspace response exceeds 1 MiB, omit verbose and include_lock or "
                         "preview one member");
  if (publish) {
    if (!same)
      files.change(Pins, solution.value());
    files.finish(run.catalog(solution));
  } else
    files.validate();
  return result;
} catch (const std::filesystem::filesystem_error &e) {
  throw Error("workspace", e.what());
}
} // namespace graphc::api
