#include "../Project.h"
#include "Build.h"
#include "graphc/Verification/Library.h"
#include <initializer_list>
#include <string_view>

namespace graphc {
namespace {
using namespace packages;
using namespace std::string_view_literals;

// Only the authoring input is embedded. The worker, package reader and
// verifier see the same graph as they would for any other local library.
// The sv literals supply their lengths without a constexpr scan of the catalog.
using Recipe = std::initializer_list<std::string_view>;
constexpr Recipe recipes[] = {
#include "Standard.inc"
};

Value readRecipe(Recipe recipe) {
  if (recipe.size() == 1)
    return parseJSON(*recipe.begin());
  std::string source;
  for (auto part : recipe)
    source.append(part);
  return parseJSON(source);
}

[[noreturn]] void usage() {
  throw Error("usage", "invalid stdlib command or options, see graphc stdlib --help");
}

struct LibrarySource {
  Manifest manifest;
  Module api;
  std::vector<Node> nodes;
  Object docs;

  explicit LibrarySource(const Value &source)
      : manifest(Manifest::parse(source.at("manifest"))) {
    std::map<NodeID, Digest> declarations;
    for (const auto &fn : source.at("functions").array()) {
      auto id = NodeID::parse(fn.at("id").string());
      const auto &label = fn.at("name").string();
      const auto &payload = fn.at("payload");
      const auto &doc = fn.at("description");
      nodes.push_back(functionNode(
          id, payload, Object{{"name", manifest.name + "." + label}, {"description", doc}}));
      Export item{id, Signature::fromPayload(payload)};
      size_t index = 0;
      std::vector<NodeID> tests;
      for (const auto &test : fn.at("tests").array()) {
        auto check = test.object();
        check["subject"] = id.str();
        auto testID = NodeID::named(id.str() + "/test/" + std::to_string(++index));
        tests.push_back(testID);
        nodes.push_back(testNode(testID, std::move(check)));
      }
      if (auto *law = fn.find("contract")) {
        std::vector<NodeID> premises;
        if (auto *dependencies = law->find("assumptions"))
          for (auto &ref : dependencies->array())
            premises.push_back(NodeID::named(ref.string() + "/contract"));
        std::optional<Value> invariant;
        if (auto *predicate = law->find("invariant"))
          invariant = *predicate;
        auto claim = makeContract(NodeID::named(id.str() + "/contract"), id,
                                  law->at("requires"), law->at("ensures"),
                                  std::move(premises), Object{}, std::move(invariant));
        item.contracts.emplace(claim.id, claim.revision);
        nodes.push_back(std::move(claim));
      }
      if (fn.at("public").boolean()) {
        api.exports.emplace(label, item);
        auto description = item.description();
        description["description"] = doc;
        if (const auto *semantic = fn.find("semantic")) {
          auto bindings = library::bindings(id, item.signature, *semantic, tests,
                                            item.contracts.empty() ? nullptr : &nodes.back());
          for (auto &binding : bindings) {
            if (library::is(binding, library::Implementation)) {
              auto identity = binding.payload.object();
              identity["id"] = binding.id.str();
              identity["revision"] = binding.revision.hex();
              description["semantic"] = std::move(identity);
              if (auto *family = fn.find("generic")) {
                if (item.contracts.empty())
                  throw Error("library", "generic representative lacks a contract", id.str());
                auto node = library::generic(binding, item.contracts.begin()->first, *family);
                auto schema = node.payload.object();
                schema["id"] = node.id.str();
                schema["revision"] = node.revision.hex();
                description["generic"] = std::move(schema);
                nodes.push_back(std::move(node));
              }
            }
            auto [it, added] = declarations.emplace(binding.id, binding.revision);
            if (it->second != binding.revision)
              throw Error("library", "conflicting definitions for shared semantic identity",
                          binding.id.str());
            if (added)
              nodes.push_back(std::move(binding));
          }
        }
        docs.emplace(label, std::move(description));
      }
    }
    nodes.push_back(api.node(*manifest.module, Object{{"name", manifest.name}}));
  }
};

Value listLibraries(std::string_view selected) {
  Array releases;
  for (auto recipe : recipes) {
    auto source = readRecipe(recipe);
    if (!selected.empty() && source.at("manifest").at("name").string() != selected)
      continue;
    LibrarySource library(source);
    releases.emplace_back(
        Object{{"manifest", library.manifest.value()}, {"exports", std::move(library.docs)}});
  }
  if (releases.empty())
    throw Error("package", "unknown standard library package");
  return Object{{"releases", std::move(releases)}};
}

Value buildLibraries(const SessionOptions &options, const char *directory, const char *config,
                     const Manifest *project = nullptr) {
  Store store(":memory:");
  Array reports;
  std::vector<Artifact> artifacts;
  std::vector<Release> catalog;
  auto read = [&](Digest id) {
    for (const auto &artifact : artifacts)
      if (artifact.release.digest == id)
        return artifact.bytes;
    throw Error("package", "missing standard library dependency");
  };
  for (auto recipe : recipes) {
    auto source = readRecipe(recipe);
    if (project && !project->dependencies.contains(source.at("manifest").at("name").string()))
      continue;
    LibrarySource library(source);
    auto draft = std::make_unique<Transaction>(store.begin());
    Object entry{{"manifest", library.manifest.value()}};
    if (!library.manifest.dependencies.empty()) {
      auto lock = resolve(library.manifest, catalog);
      auto linked = plan(store, *draft, lock, read,
                         {options.runner, options.target, options.cache, Policy::Tested,
                          Access::Specification, options.solver, options.jobs});
      if (!linked.transaction)
        return linked.result;
      entry["dependencies"] = linked.result.at("verification");
      draft = std::move(linked.transaction);
    }
    for (const auto &node : library.nodes)
      draft->putExact(node);
    Engine engine(store, draft->preview(), options.cache);
    registerVerification(engine, options.target, options.runner, options.solver);
    auto report = verify(engine, Policy::Tested, options.jobs);
    entry["verification"] = report.value(engine);
    if (!report.ok()) {
      entry["ok"] = false;
      return entry;
    }
    auto artifact = pack(engine.view(), library.manifest);
    entry["digest"] = artifact.release.digest.hex();
    entry["bytes"] = artifact.bytes.size();
    catalog.push_back(artifact.release);
    artifacts.push_back(std::move(artifact));
    reports.emplace_back(std::move(entry));
  }
  auto index = storeCatalog(directory, artifacts);
  auto sources = index.config(directory);
  if (config)
    writeExclusive(config, json(sources) + "\n");
  return Object{{"ok", true},
                {"index", index.digest.hex()},
                {"count", index.count},
                {"config", std::move(sources)},
                {"releases", std::move(reports)}};
}

namespace fs = std::filesystem;

Manifest application() {
  Manifest root{"local.app", Version::parse("1.0.0"), {}, {}};
  for (auto recipe : recipes) {
    auto manifest = Manifest::parse(readRecipe(recipe).at("manifest"));
    root.dependencies.try_emplace(manifest.name, Range::parse("^2.0.0"));
  }
  return root;
}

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
    auto built = buildLibraries(options, catalog.c_str(), nullptr, &root);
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
    return listLibraries(argc == 4 ? pathArgument(argv[3]) : "");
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
