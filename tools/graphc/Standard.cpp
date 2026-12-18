#include "../../lib/API/Standard.h"
#include "../Project.h"
#include "Build.h"

namespace graphc {
namespace {
using namespace packages;
using api::standard::application;

[[noreturn]] void usage() {
  throw Error("usage", "invalid stdlib command or options, see graphc stdlib --help");
}

Value buildLibraries(const SessionOptions &options, const char *directory, const char *config,
                     const Manifest *project = nullptr, const Lockfile *bootstrap = nullptr) {
  Store store(":memory:");
  std::vector<Artifact> artifacts;
  auto built = api::standard::build(store, options, artifacts, project);
  if (!built.at("ok").boolean())
    return built;
  // An init lock records the newest bundled release of each bootstrap
  // package at creation. Reconstruct the original index during repair.
  // Never apply this filter to a general stdlib or workspace build.
  if (bootstrap)
    std::erase_if(artifacts, [&](const Artifact &artifact) {
      auto &manifest = artifact.release.manifest;
      auto pin = bootstrap->packages.find(manifest.name);
      return pin != bootstrap->packages.end() &&
             manifest.version.precedence(pin->second.manifest.version) > 0;
    });
  auto index = storeCatalog(directory, artifacts);
  auto sources = index.config(directory);
  if (config)
    writeExclusive(config, json(sources) + "\n");
  return Object{{"ok", true},
                {"index", index.digest.hex()},
                {"count", index.count},
                {"config", std::move(sources)},
                {"releases", std::move(built.at("releases"))}};
}

namespace fs = std::filesystem;

Value localCatalog(const Value &index) {
  return Object{{"format", Sources::Format},
                {"sources", Array{Object{{"directory", "catalog"}, {"index", index}}}}};
}

Value bootstrap(Project project, SessionOptions options) {
  auto dir = project.root / ".graphc";
  auto config = dir / "sources.json", lockfile = dir / "graphc.lock",
       catalog = dir / "catalog";
  if (project.database != dir / "graph.sqlite" ||
      (!project.packages.empty() && project.packages != config))
    throw Error("project", "custom project already present, use graphc package install");

  auto root = application();
  // Restore exactly the previous bootstrap manifest, including its original
  // catalog index. Adding service packages is a deliberate dependency edit.
  auto selectRoot = [&](const Lockfile &lock) {
    auto previous = root;
    previous.dependencies.erase("std.resource");
    if (lock.root.value() == previous.value()) {
      root = std::move(previous);
      return;
    }
    previous.dependencies.erase("std.net");
    previous.dependencies.erase("std.http");
    if (lock.root.value() == previous.value())
      root = std::move(previous);
  };
  std::optional<Lockfile> pins;
  if (Project::localFile(lockfile)) {
    pins = Lockfile::parse(optionDocument(lockfile.c_str(), "lockfile"));
    selectRoot(*pins);
    if (pins->root.value() != root.value())
      throw Error("lockfile", "existing lock belongs to a different project");
  }
  bool hasCatalog = Project::localDirectory(catalog);
  std::optional<Value> sources;
  if (!project.packages.empty()) {
    sources = optionDocument(config.c_str(), "package_source");
    const auto &entries = sources->at("sources").array();
    if (entries.size() != 1 || *sources != localCatalog(entries.front().at("index")))
      throw Error("project", "custom package sources present, use graphc package install");
    auto index = Digest::parse(entries.front().at("index").string());
    hasCatalog = hasCatalog && Project::localFile(catalog / (index.hex() + ".index.json"));
  }
  auto store = project.open();
  auto base = store->head();
  auto state = installed(base);
  if (state) {
    if (!pins)
      selectRoot(state->lock);
    if (state->lock.root.value() != root.value() ||
        (pins && pins->digest() != state->lock.digest()))
      throw Error("lockfile", "installed packages differ, use graphc package update");
    pins = state->lock;
  } else if (base.size()) {
    throw Error("project", "existing graph is not empty, use graphc package install");
  }

  Object result = project.description().object();
  result["packages"] = config.string();
  result["lock"] = lockfile.string();
  result["ok"] = true;
  result["unchanged"] = state.has_value();
  result["commit"] = base.id();
  // A no-op needs only an integrity check. Never grant a project-supplied
  // index permission to install code. Derive new installations exclusively
  // from the recipes distributed with this executable.
  bool rebuild = !state || !sources || !hasCatalog;
  if (!rebuild) {
    options.sources = project.sources();
    for (const auto &release : options.sources->catalog())
      if (!Project::localFile(catalog / (release.digest.hex() + ".gcp"))) {
        rebuild = true;
        break;
      }
  }
  if (project.existing)
    project.ignoreLocalFiles();
  if (rebuild) {
    auto built =
        buildLibraries(options, catalog.c_str(), nullptr, &root, pins ? &*pins : nullptr);
    if (!built.at("ok").boolean())
      return built;
    auto generated = localCatalog(built.at("index"));
    if (sources && generated != *sources)
      throw Error("project",
                  "bundled index differs from existing sources, refusing to replace them");
    options.sources = std::make_shared<Sources>(Sources::open(generated, dir));
    sources = std::move(generated);
  }
  result["catalog_built"] = rebuild;
  result["releases"] = options.sources->catalog().size();
  auto lock = resolve(root, options.sources->catalog(), pins ? &*pins : nullptr);
  result["lock_digest"] = lock.digest().hex();
  result["installed"] = lock.packages.size();
  for (const auto &item : options.sources->catalog())
    (void)options.sources->read(item.digest);

  auto saveFiles = [&] {
    if (project.packages.empty())
      writeExclusive(config, json(*sources) + "\n");
    if (!Project::localFile(lockfile))
      writeExclusive(lockfile, json(lock.value()) + "\n");
    if (optionDocument(config.c_str(), "package_source") != *sources ||
        Lockfile::parse(optionDocument(lockfile.c_str(), "lockfile")).digest() !=
            lock.digest())
      throw Error("conflict", "project sources or lock changed during initialization");
  };
  if (state) {
    saveFiles();
    return result;
  }

  options.policy = Policy::Tested;
  options.access = Access::Specification;
  Session session(*store, std::move(options));
  auto tx = session.call("graph.begin").at("tx");
  auto staged = session.call(
      "graph.package_install",
      Object{{"tx", tx}, {"preview", false}, {"if_base", base.id()}, {"lock", lock.value()}});
  if (!staged.at("ok").boolean())
    return staged;
  saveFiles();
  auto publication = session.call("graph.commit", Object{{"tx", tx}});
  if (!publication.at("ok").boolean())
    return publication;
  auto verified = staged.at("verification").object();
  verified.erase("results");
  result["verification"] = std::move(verified);
  result["commit"] = publication.at("committed");
  return result;
}
} // namespace

Value initCommand(int argc, char **argv) try {
  ProjectOptions project;
  std::vector<char *> common{argv[0]};
  bool jobs = false;
  for (int i = 2; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--no-cache" || flag == "--jobs") {
      jobs |= flag == "--jobs";
      collectOption(common, i, argc, argv);
    } else if (project.project.empty() && !flag.starts_with("-"))
      project.project = pathArgument(argv[i]);
    else
      throw Error("usage", "graphc init [DIR] [--jobs 1..16] [--no-cache]");
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1);
  if (!jobs)
    options.jobs = 4;
  if (!project.project.empty())
    fs::create_directories(project.project);
  return bootstrap(Project::discover(project), std::move(options));
} catch (const fs::filesystem_error &e) {
  throw Error("project", e.what());
}

Value standardCommand(int argc, char **argv) {
  if (argc >= 3 && argc <= 4 && std::string_view(argv[2]) == "list")
    return api::standard::list(argc == 4 ? pathArgument(argv[3]) : "");
  if (argc < 4 || std::string_view(argv[2]) != "build")
    usage();
  auto directory = pathArgument(argv[3]);
  const char *config = nullptr;
  std::vector<char *> common{argv[0]};
  for (int i = 4; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--config" && !config && i + 1 < argc)
      config = pathArgument(argv[++i]);
    else if (flag == "--jobs" || flag == "--no-cache")
      collectOption(common, i, argc, argv);
    else
      usage();
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1);
  return buildLibraries(options, directory, config);
}
} // namespace graphc
