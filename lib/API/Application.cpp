#include "../Verification/Application.h"
#include "../Verification/Assertions.h"
#include "Application.h"
#include "Internal.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Runtime/WebAssembly.h"
#include "graphc/Semantics/Tasks.h"
#include "graphc/Verification/Library.h"
#include <algorithm>
#include <llvm/ADT/ScopeExit.h>

namespace graphc::api {
namespace {
using namespace packages;
using namespace app;

Value localConfig(const Digest &index) {
  return Object{{"format", Sources::Format},
                {"sources", Array{Object{{"directory", "catalog"}, {"index", index.hex()}}}}};
}

// Snapshot identity deliberately omits authoring metadata. An out-of-band
// graph edit, even a rename, must not be discarded by source publication.
Object managed(const Snapshot &snapshot) {
  Array bindings;
  for (const auto &[id, node] : snapshot.nodes())
    bindings.emplace_back(
        Array{id.str(), hash("app-binding/1", encode(node->bindingData())).hex()});
  return {{"format", "graphc.app-state/1"},
          {"snapshot", snapshot.digest().hex()},
          {"bindings", hash("app-bindings/1", encode(bindings)).hex()}};
}

class CatalogSet {
  const SessionOptions &options;
  std::optional<Sources> local;
  std::map<Digest, Artifact> bundled;
  std::vector<Release> choices;
  std::set<Digest> cached;

public:
  CatalogSet(Files &files, const SessionOptions &options, const Lockfile *pins)
      : options(options) {
    auto add = [&](const Sources &sources, bool cachedSource) {
      for (const auto &release : sources.catalog()) {
        auto &name = release.manifest.name;
        if (pins && pins->packages.contains(name) &&
            pins->packages.at(name).digest != release.digest)
          continue;
        // A generated cache may only restore an existing pin. It cannot
        // supply new dependencies when the operator chooses another catalog.
        if (cachedSource) {
          if (!pins || !pins->packages.contains(name))
            continue;
          cached.insert(release.digest);
        }
        choices.push_back(release);
      }
    };
    if (auto config = files.document(app::Catalog)) {
      const auto &entries = config->at("sources").array();
      if (entries.size() != 1)
        throw Error("application", "expected a single generated catalog");
      auto index = Digest::parse(entries.front().at("index").string());
      if (*config != localConfig(index))
        throw Error("application", "unmanaged application source configuration");
      local = Sources::open(*config, files.output);
      add(*local, true);
    }
    if (options.sources)
      add(*options.sources, false);
  }

  Object supplement(Store &store, const Manifest &root, Counts &counts) {
    auto imports = root;
    imports.dependencies.clear();
    std::set<std::string> seen;
    std::multimap<std::string, const Manifest *> index;
    for (const auto &item : choices)
      index.emplace(item.manifest.name, &item.manifest);
    std::vector<const Manifest *> work{&root};
    while (!work.empty()) {
      auto *next = work.back();
      work.pop_back();
      for (const auto &[name, range] : next->dependencies) {
        if (!seen.insert(name).second)
          continue;
        if (seen.size() > 4096)
          throw Error("limit", "application catalog closure is too large");
        auto [start, end] = index.equal_range(name);
        for (auto it = start; it != end; ++it)
          work.push_back(it->second);
        if (start == end && name.starts_with("std."))
          imports.dependencies.emplace(name, range);
      }
    }
    if (imports.dependencies.empty())
      return {{"ok", true}};
    auto result = addBundled(store, options, imports, counts, bundled);
    for (auto &[id, item] : bundled)
      choices.push_back(item.release);
    return result;
  }

  Lockfile resolveApp(const Manifest &root, const Lockfile *pins, bool add) const {
    auto lock = resolve(root, choices, add ? nullptr : pins);
    if (pins && add)
      for (const auto &[name, pin] : pins->packages)
        if (!lock.packages.contains(name) || lock.packages.at(name).digest != pin.digest)
          throw Error("lockfile", "adding a dependency cannot replace " + name);
    return lock;
  }

  std::string read(Digest id) const {
    if (cached.contains(id))
      return local->read(id);
    if (auto it = bundled.find(id); it != bundled.end())
      return it->second.bytes;
    if (options.sources)
      return options.sources->read(id);
    throw Error("package_source", "missing locked application dependency");
  }

  void select(Files &files, const Lockfile &lock) const {
    std::vector<Artifact> objects;
    size_t remaining = MaxInstallationBytes;
    for (const auto &[name, release] : lock.packages) {
      auto bytes = read(release.digest);
      if (bytes.size() > remaining)
        throw Error("limit", "application packages exceed 64 MiB");
      remaining -= bytes.size();
      objects.push_back({release, std::move(bytes)});
    }
    auto index = storeCatalog(files.output / "catalog", objects);
    files.change(app::Catalog, localConfig(index.digest));
  }
};

Object failReport(Object summary, Counts &counts) {
  if (summary.contains("results"))
    boundReport(summary, Object{});
  summary["stats"] = std::move(counts.data);
  return summary;
}
} // namespace

Value application(std::string_view op, const SessionOptions &launch, const Value &args,
                  std::map<Digest, Output> &outputs, InvocationControl control) try {
  const auto *expected = args.find("verify_build");
  const bool reproduce = expected || flag(args, "reproducible");
  auto options = launch;
  if (reproduce)
    options.cache = CacheMode::Disabled;
  if (!options.workspace || !options.application)
    throw Error("application", "start in a project directory or use --project");
  const auto &host = *options.application;
  bool init = op == "graph.app_init", add = op == "graph.app_add",
       buildApp = op == "graph.app_build", run = op == "graph.app_run";
  bool publish =
      buildApp || op == "graph.app_install" ||
      (add && !flag(args, "preview") && (host.directAdd || args.find("if_review")));
  if ((init || publish) && options.access != Access::Specification)
    throw Error(
        "protected",
        "writing application files, graph or executables requires specification access");
  if (reproduce && (!buildApp || flag(args, "wasm") || flag(args, "webgpu")))
    throw Error("build_receipt", "reproduction requires a native source application build");
  if (expected && (!expected->find("format") || expected->at("format") != NativeBuildReceipt))
    throw Error("build_receipt", "expected a graphc.native-build/1 receipt");
  if (args.find("if_review") && flag(args, "preview"))
    throw Error("field", "choose preview or if_review");
  auto root = options.workspace->root;
  Files files({root, root / ".graphc" / "app"});
  if (host.database != root / ".graphc" / "graph.sqlite")
    throw Error("application", "refusing to replace a custom project store");
  if (init)
    return app::scaffold(files, args);
  auto source = app::Source::load(files);
  std::optional<Lockfile> pins;
  if (auto lock = files.document(app::Pins))
    pins = Lockfile::parse(*lock);
  if (!pins && (reproduce || flag(args, "locked")))
    throw Error("lockfile", "missing graphc.lock, run graphc install");
  if (pins && pins->root.value() != source.manifest.value())
    throw Error("lockfile",
                "package.json differs from graphc.lock, use graphc add for new dependencies");
  // Capture exact source bytes before reading any machine-local installation state.
  std::optional<app::Reproduction> reproduction;
  if (reproduce)
    reproduction.emplace(files.identity(), expected);
  if (add) {
    auto &deps = args.at("packages").object();
    if (deps.empty())
      throw Error("field", "expected at least one dependency");
    for (const auto &[name, range] : deps)
      if (!source.manifest.dependencies.emplace(name, Range::parse(range.string())).second)
        throw Error("exists", "dependency already present: " + name);
    (void)Manifest::parse(source.manifest.value());
    files.change("package.json", source.manifest.value());
  }
  auto store = files.applicationStore(host.database);
  auto transaction = store->begin();
  auto base = transaction.base();
  auto state = files.document(app::State);
  if (base.size() && (!state || *state != managed(base)))
    throw Error(
        "conflict",
        "the application store contains independent edits, preserve them before rebuilding");
  auto previous = installed(base);
  if (previous && (!pins || previous->lock.digest() != pins->digest()))
    throw Error("lockfile", "the installed application and graphc.lock differ");
  Counts counts;
  CatalogSet catalog(files, options, pins ? &*pins : nullptr);
  auto supplemental = catalog.supplement(*store, source.manifest, counts);
  if (!supplemental.at("ok").boolean())
    return supplemental;
  auto lock = catalog.resolveApp(source.manifest, pins ? &*pins : nullptr, add);
  auto digest = lock.digest();
  // Strip only previously managed application sources. Keep all installed
  // bindings for the ordinary package upgrade and equivalence gates.
  auto candidate = std::make_unique<Transaction>(store->scratch(base));
  if (previous)
    for (auto id : base.select())
      if (id != lockID() && !previous->owners.contains(id))
        candidate->erase(id);
  if (!previous || previous->lock.digest() != digest) {
    // This transaction has no branch and can never commit. The publishing
    // branch requires full specification access before it can be opened.
    auto planned = plan(*store, *candidate, lock, [&](Digest id) { return catalog.read(id); },
                        {options.runner, options.target, options.cache, Policy::Tested,
                         Access::Specification, options.solver, options.jobs});
    counts.add(planned.result.at("verification"));
    if (!planned.transaction) {
      if (!planned.result.at("verification").at("ok").boolean())
        return failReport(planned.result.at("verification").object(), counts);
      return planned.result;
    }
    candidate = std::move(planned.transaction);
  } else {
    // Check the selected artifact bytes even on warm no-op installations.
    for (const auto &[name, release] : lock.packages)
      (void)catalog.read(release.digest);
  }
  auto dependencies = installed(candidate->preview());
  if (!dependencies)
    throw Error("package", "missing installation receipt");
  auto entry = source.stage(*candidate, *dependencies);
  auto graph = candidate->preview();
  auto changes = graph.changesFrom(base);
  if (publish)
    detail::authorizeEdit(base, graph, options.access,
                          options.cache == CacheMode::Persistent ? store.get() : nullptr);

  Object policy;
  options.policy.identify(policy);
  bool webgpu = flag(args, "webgpu");
  if (webgpu && flag(args, "wasm"))
    throw Error("target", "choose one browser output");
  bool browser = webgpu || flag(args, "wasm");
  auto review = hash(webgpu    ? "app-review/webgpu/1"
                     : browser ? "app-review/wasm/1"
                               : "app-review/1",
                     encode(Array{files.identity().hex(), base.id(), base.digest().hex(),
                                  graph.digest().hex(), entry.str(), digest.hex(), policy,
                                  options.target.identity(), options.runner.identity(),
                                  options.runner.timeout.count(), options.solver.timeoutMs,
                                  options.solver.resourceLimit}));
  std::optional<Digest> adapterPolicy;
  if (!host.adapterPolicy.isNull()) {
    adapterPolicy = hash("adapter-policy/1", encode(host.adapterPolicy));
    review = hash("app-review/adapter-policy/1",
                  encode(Array{review.hex(), adapterPolicy->hex()}));
  }
  auto checkReview = [&] {
    if (auto *pin = args.find("if_review"); pin && Digest::parse(pin->string()) != review)
      throw Error("conflict",
                  "application sources, resolution, head, toolchain or policy changed");
  };
  if (!webgpu)
    checkReview();
  Engine engine(*store, graph, options.cache, control);
  registerVerification(engine, options.target, options.runner, options.solver);
  bool inspect = op == "graph.app_obligations";
  auto report = inspect ? verify(engine, options.policy, options.jobs)
                        : detail::verifyApplication(engine, options.policy, options.jobs);
  control.check();
  // Checked drafts often change before their fixtures. A failing example
  // must still fail inspection, but need not hide a protocol diagnostic
  // when the graph itself passed structural verification.
  const bool verified = report.ok();
  auto failure = [&]() {
    counts.accumulate(statistics(engine));
    auto answer = failReport(report.value(engine).object(), counts);
    answer["ok"] = false;
    if (inspect)
      answer["written"] = false;
    return answer;
  };
  if (!verified && (!inspect || !report.diagnostics.empty()))
    return failure();
  bool tracked = false;
  Object checkedPolicy;
  Array outstanding;
  Array selected;
  auto *rules = source.policy.isNull() ? nullptr : &source.policy;
  try {
    source.policy = bindClassifications(graph, &*dependencies, entry, source.policy);
    Object operations;
    if (rules)
      operations = rules->at("operations").object();
    tracked = checkApplicationResources(graph, *dependencies, entry, source.service,
                                        rules ? &operations : nullptr);
    if (rules) {
      auto merged = rules->object();
      merged["operations"] = std::move(operations);
      *rules = std::move(merged);
      checkedPolicy = checkObligations(engine, entry, *rules, outstanding);
      if (source.service)
        checkStateClassification(*rules);
    }
    if (verified) {
      selected = library::checkResolutions(
          engine, options.policy, entry, false, options.runner.memoryBytes,
          browser
              ? std::optional<std::string_view>(webgpu ? "webgpu" : "wasm32-unknown-unknown")
              : std::nullopt);
      for (const auto &item : selected)
        if (auto *checked = item.find("semantic_obligations"))
          if (!rules || item.at("entry") != entry.str() ||
              checked->at("policy") != checkedPolicy.at("policy"))
            throw Error("obligation_policy",
                        "application must use the checked composition entry and policy",
                        item.at("entry").string());
    }
  } catch (const Error &error) {
    if (!inspect)
      throw;
    auto answer = failure();
    answer["diagnostic"] = diagnostic(error);
    answer["outstanding"] = std::move(outstanding);
    if (rules && rules->find("classifications"))
      answer["classifications"] = rules->at("classifications");
    return answer;
  }
  if (!verified)
    return failure();
  BrowserReview browserReview;
  std::optional<Runner::ObjectPins> selectedObjects;
  if (!browser && (run || buildApp))
    selectedObjects = report.reviewedObjects().selection(engine, entry, options.jobs);
  auto *evidence = selectedObjects ? &*selectedObjects : nullptr;
  auto sig = readSignature(graph, entry);
  Object result{{"ok", true},
                {"entry", entry.str()},
                {"kind", source.service ? "service" : "command"},
                {"snapshot", graph.digest().hex()},
                {"checked", report.checked},
                {"obligations", report.evidence.size() + report.analyses.size()},
                {"packages", lock.packages.size()},
                {"lock_digest", digest.hex()},
                {"review", review.hex()},
                {"changes", delta(pins ? &*pins : nullptr, lock, false)},
                {"trust", trust(lock)},
                {"operations", capabilityTable(sig.capabilities)},
                {"package_resources_checked", tracked},
                {"database", host.database.string()},
                {"unchanged", changes.empty()},
                {"written", publish}};
  if (!browser && (publish || op == "graph.app_test" || op == "graph.app_preview"))
    reportMutationTests(result, graph, &base, options, args);
  if (adapterPolicy)
    result["adapter_policy"] = adapterPolicy->hex();
  if (!report.analyses.empty())
    result["analysis_checks"] = report.analyses.size();
  if (rules || inspect) {
    checkedPolicy["enabled"] = bool(rules);
    checkedPolicy["outstanding"] = std::move(outstanding);
    result["semantic_obligations"] = std::move(checkedPolicy);
  }
  if (auto *behavior = rules ? rules->find("behavior") : nullptr) {
    result["behavior_checks"] = behavior->object().size();
    result["obligations"] =
        result.at("obligations").unsignedInteger() + behavior->object().size();
  }
  if (auto tasks = taskSchedule(graph, entry); !tasks.isNull())
    result["tasks"] = describeTasks(tasks);
  if (source.transport)
    result["transport_package"] = *source.transport;
  if (!selected.empty())
    result["resolutions"] = std::move(selected);
  if (flag(args, "include_lock"))
    result["lock"] = lock.value();
  if (flag(args, "verbose"))
    result["signature"] = sig.description();
  if (publish) {
    if (!pins || pins->digest() != digest)
      files.change(app::Pins, lock.value());
    catalog.select(files, lock);
    files.change(app::State, managed(graph));
    for (auto id : changes)
      if (auto *node = graph.find(id))
        transaction.putExact(*node);
      else
        transaction.erase(id);
    if (!transaction.preview().changesFrom(graph).empty())
      throw Error("conflict", "application graph changed while preparing commit");
  }
  files.validate();
  if (browser) {
    browserReview = report.reviewedBrowser(webgpu);
    browserReview.requireEntry(entry);
    if (source.service || source.transport || host.compile || !host.links.isNull() ||
        host.approvedPolicy || !sig.capabilities.empty())
      throw Error("wasm",
                  "browser applications cannot use native adapters, services or host grants");
    result["target"] = webgpu ? "webgpu" : "wasm32-unknown-unknown";
  }
  fs::path buildDirectory;
  llvm::scope_exit discardBuild([&] {
    if (!buildDirectory.empty()) {
      std::error_code ignored;
      fs::remove_all(buildDirectory, ignored);
    }
  });
  if (webgpu || (buildApp && browser)) {
    auto module = webgpu ? linkWebGPU(engine, entry) : linkWebAssembly(engine, entry);
    browserReview.check(module);
    result["artifact"] = module.manifest.at(webgpu ? "bundle" : "sha256");
    if (webgpu) {
      // The exact device program, reference and host are reviewed as a unit.
      // Preview links in a disposable directory and publishes no files.
      review = hash("app-review/browser-gpu-bundle/1",
                    encode(Array{review.hex(), result.at("artifact")}));
      checkReview();
      result["review"] = review.hex();
      result["kernel"] = module.manifest.at("kernel");
    }
    result["units"] = module.manifest.at("objects").object().size();
    result["link_executions"] = 1;
    if (buildApp) {
      auto directory = files.output / ("web-" + NodeID::random().str());
      publishBrowserModule(module, directory);
      result["browser"] = directory.string();
    }
  } else if (buildApp) {
    std::optional<Digest> cachePins;
    if (!reproduce && !source.service && !source.transport && !host.compile &&
        host.links.isNull() && !options.grants && options.cache == CacheMode::Persistent)
      cachePins = hash(
          "native-export-app/1",
          encode(Array{nativeExportPins(graph, options, &report).hex(),
                       files.identity().hex(), lock.digest().hex(),
                       rules ? Value(packages::obligationDigest(*rules).hex()) : Value{}}));
    result.merge(app::build(engine, options, lock, entry, source.service, source.transport,
                            files.output, evidence, rules,
                            reproduction ? &*reproduction : nullptr, cachePins));
    buildDirectory = fs::path(result.at("binary").string()).parent_path();
  }
  if (run) {
    auto bounded = options;
    if (rules && rules->find("deadline_ms"))
      bounded.runner.timeout =
          std::min(bounded.runner.timeout,
                   std::chrono::milliseconds(rules->at("deadline_ms").unsignedInteger()));
    result.merge(
        app::execute(engine, bounded, args, entry, source.service, evidence, outputs));
  }
  counts.accumulate(statistics(engine));
  result["stats"] = std::move(counts.data);
  if (json(result).size() > 1024 * 1024 - 256)
    throw Error("limit", "application response exceeds 1 MiB, omit verbose and include_lock");
  if (publish) {
    control.check();
    auto commit = base.id();
    files.finish({}, [&] {
      if (!changes.empty())
        commit = transaction.commit().id();
      else if (store->headID() != base.id())
        throw Error("conflict", "application head changed");
    });
    result["committed"] = commit;
  } else
    files.validate();
  discardBuild.release();
  return result;
} catch (const std::filesystem::filesystem_error &e) {
  throw Error("application", e.what());
}
} // namespace graphc::api
