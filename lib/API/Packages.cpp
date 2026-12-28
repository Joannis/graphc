#include "Internal.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Sources.h"

namespace graphc {
namespace {
using namespace packages;

Value listInstalled(const Snapshot &snapshot, const Value &args) {
  auto state = installed(snapshot);
  api::Page page(args);
  Object header{{"installed", state.has_value()}, {"snapshot", snapshot.digest().hex()}};
  if (state) {
    header["root"] = state->lock.root.value();
    header["lock_digest"] = state->lock.digest().hex();
    header["bindings"] = state->owners.size();
    if (api::flag(args, "include_lock"))
      header["lock"] = state->lock.value();
    for (const auto &[name, library] : state->libraries) {
      if (auto *filter = args.find("name"); filter && name != filter->string())
        continue;
      page.append([&] {
        auto &release = state->lock.packages.at(name);
        Object exports;
        for (auto &[label, descriptor] : library.api.exports)
          exports.emplace(label, descriptor.target.str());
        Object item{{"name", name},
                    {"version", release.manifest.version.str()},
                    {"digest", release.digest.hex()},
                    {"direct", state->lock.root.dependencies.contains(name)},
                    {"members", library.members.size()},
                    {"exports", std::move(exports)}};
        const auto &manifest = release.manifest;
        if (!manifest.nativeDependency.empty())
          item["native_dependency"] = manifest.nativeDependency;
        const auto &contract =
            manifest.transport.isNull() ? manifest.native : manifest.transport;
        if (!contract.isNull()) {
          Object summary{{"abi", contract.at("abi")},
                         {"library", contract.at("library")},
                         {"version", contract.at("version")}};
          if (auto *options = contract.find("options"))
            summary["options"] = *options;
          if (auto *ops = contract.find("operations"))
            summary["operations"] = ops->object().size();
          else
            summary["capability"] = contract.at("capability");
          item[manifest.transport.isNull() ? "native" : "transport"] = std::move(summary);
        }
        if (api::flag(args, "verbose")) {
          item["manifest"] = release.manifest.value();
          item["interface"] = library.api.payload().at("interface");
          item["imports"] = library.imports;
        }
        return item;
      });
    }
  }
  return std::move(page).finish(std::move(header));
}

Lockfile select(const Sources &sources, const Value &args, const Installation *existing,
                bool update) {
  std::optional<Lockfile> pins;
  if (const auto *lock = args.find("lock"))
    pins = Lockfile::parse(*lock);
  if (!update && existing) {
    if (pins && pins->digest() != existing->lock.digest())
      throw Error("lockfile", "use a package update to change existing pins");
    pins = existing->lock;
  }
  std::optional<Manifest> requested;
  if (const auto *manifest = args.find("manifest"))
    requested = Manifest::parse(*manifest);
  else if (pins)
    requested = pins->root;
  else if (existing)
    requested = existing->lock.root;
  if (!requested)
    throw Error("manifest", "missing root package manifest");
  auto lock = resolve(*requested, sources.catalog(), pins ? &*pins : nullptr);
  // A generated lock must be consumable through the same bounded JSON codec.
  (void)parseJSON(json(lock.value()) + "\n");
  return lock;
}
} // namespace

bool Session::workspaceOperation(std::string_view op) {
  return op.starts_with("graph.app_") || op == "graph.package_init" ||
         op == "graph.package_build" || op == "graph.package_test" ||
         op == "graph.package_preview" || op == "graph.package_add" ||
         op == "graph.package_upgrade" || op == "graph.package_audit";
}

Value Session::package(std::string_view op, const Value &args,
                       const InvocationControl &control) {
  if (op == "graph.packages")
    return listInstalled(view(args), args);
  if (workspaceOperation(op))
    return api::workspace(op, options, args);
  if (!options.sources)
    throw Error("package_source", "no trusted package sources configured by the launcher");
  const auto &sources = *options.sources;
  if (op == "graph.package_catalog") {
    api::Page page(args);
    for (const auto &release : sources.catalog())
      if (!args.find("name") || args.at("name").string() == release.manifest.name)
        page.append([&] { return release.value(); });
    return std::move(page).finish();
  }
  if (op == "graph.package_resolve") {
    auto lock = select(sources, args, nullptr, false);
    return Object{{"lock", lock.value()}, {"lock_digest", lock.digest().hex()}};
  }

  bool preview = !args.find("preview") || api::flag(args, "preview");
  if (!preview && !args.find("tx"))
    throw Error("transaction", "staging a package change requires a transaction");
  if (options.access != Access::Specification)
    throw Error("protected",
                "installing or upgrading packages requires specification access");
  std::unique_ptr<Transaction> transient;
  if (!args.find("tx"))
    transient = std::make_unique<Transaction>(store.begin(api::text(args, "branch", "main")));
  auto &current = transient ? transient : draft(args);
  if (auto *base = args.find("if_base"); base && base->integer() != current->base().id())
    throw Error("conflict", "package transaction base changed");
  auto previous = packages::installed(current->preview());
  bool update = op == "graph.package_update";
  if (update && !previous)
    throw Error("lockfile", "no installed dependencies, use package_install first");
  auto lock = select(sources, args, previous ? &*previous : nullptr, update);
  auto read = [&](Digest digest) { return sources.read(digest); };
  auto proposed =
      packages::plan(store, *current, lock, read,
                     {options.runner, options.target, options.cache, options.policy,
                      options.access, options.solver, options.jobs});
  if (auto *review = args.find("if_review");
      review && proposed.review != Digest::parse(review->string()))
    throw Error("conflict", "reviewed package plan or source graph changed");
  auto &result = proposed.result;
  api::boundReport(std::get<Object>(result.at("verification").data), Object{});
  result["unchanged"] = previous && previous->lock.digest() == lock.digest();
  result["staged"] = false;
  if (proposed.transaction && preview) {
    // Keep only the exact portable pins. Replay passes through source checks,
    // policy, verification and the proof gate again against the current draft.
    lastReview.emplace(ReviewedEdit{proposed.review, api::text(args, "tx"), std::string(op),
                                    Object{{"lock", lock.value()}, {"preview", false}}});
  } else if (proposed.transaction) {
    result["staged"] = true;
    return stageEdit(current, std::move(proposed.transaction), std::move(result), control,
                     true);
  }
  return std::move(result);
}
} // namespace graphc
