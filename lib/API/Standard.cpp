#include "Standard.h"
#include "graphc/API/JSON.h"
#include "graphc/Verification/Library.h"
#include <initializer_list>
#include <string_view>
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
#include "../../tests/Diagnostics/CatalogProfile.h"
#endif

namespace graphc::api::standard {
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
        if (auto *wrapper = payload.find("inline"))
          description["inline"] = *wrapper;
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

} // namespace

Value list(std::string_view selected) {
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

Value build(Store &store, const SessionOptions &options, std::vector<Artifact> &artifacts,
            const Manifest *project, const Lockfile *bootstrap) {
  Array reports;
  std::vector<Release> catalog;
  std::set<std::string, std::less<>> needed;
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
  // Public full-catalog fixture only: never profile project-specific callers.
  auto profile = [&](size_t release, std::string_view phase, std::string_view event,
                     const Value *report = nullptr) {
    if (!project && !bootstrap)
      diagnostic::catalogEvent(release, options.cache == CacheMode::Disabled, phase, event, report);
  };
  profile(0, "build", "begin");
#endif
  // An init lock records the newest bundled release per package at
  // creation. A later recipe must not change the old index or add proofs
  // and dependencies to the work needed for a repair.
  auto available = [&](const Manifest &recipe) {
    if (!bootstrap)
      return true;
    auto pin = bootstrap->packages.find(recipe.name);
    return pin == bootstrap->packages.end() ||
           recipe.version.precedence(pin->second.manifest.version) <= 0;
  };
  if (project) {
    for (auto &[name, range] : project->dependencies)
      needed.insert(name);
    // Recipes are distributed in dependency order. A reverse pass picks
    // precisely the prerequisites of the requested standard packages.
    for (auto it = std::rbegin(recipes); it != std::rend(recipes); ++it) {
      auto recipe = Manifest::parse(readRecipe(*it).at("manifest"));
      if (needed.contains(recipe.name) && available(recipe))
        for (auto &[dep, range] : recipe.dependencies)
          needed.insert(dep);
    }
  }
  auto read = [&](Digest id) {
    for (const auto &artifact : artifacts)
      if (artifact.release.digest == id)
        return artifact.bytes;
    throw Error("package", "missing standard library dependency");
  };
  for (auto recipe : recipes) {
    auto source = readRecipe(recipe);
    if (project && !needed.contains(source.at("manifest").at("name").string()))
      continue;
    if (bootstrap && !available(Manifest::parse(source.at("manifest"))))
      continue;
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
    auto release = reports.size() + 1;
    profile(release, "release", "begin");
#endif
    LibrarySource library(source);
    // A project may already contain an application and earlier versions.
    // Recipes always start with an empty graph, sharing only query storage.
    auto draft = std::make_unique<Transaction>(store.scratch(store.head().subset({})));
    Object entry{{"manifest", library.manifest.value()}};
    if (!library.manifest.dependencies.empty()) {
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
      profile(release, "dependencies", "begin");
#endif
      auto lock = resolve(library.manifest, catalog);
      auto linked = plan(store, *draft, lock, read,
                         {options.runner, options.target, options.cache, Policy::Tested,
                          Access::Specification, options.solver, options.jobs});
      if (!linked.transaction) {
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
        profile(release, "dependencies", "failed");
#endif
        return linked.result;
      }
      entry["dependencies"] = linked.result.at("verification");
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
      profile(release, "dependencies", "end", &entry.at("dependencies"));
#endif
      draft = std::move(linked.transaction);
    }
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
    profile(release, "verification", "begin");
#endif
    for (const auto &node : library.nodes)
      draft->putExact(node);
    Engine engine(store, draft->preview(), options.cache);
    registerVerification(engine, options.target, options.runner, options.solver);
    auto report = verify(engine, Policy::Tested, options.jobs);
    entry["verification"] = report.value(engine);
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
    profile(release, "verification", "end", &entry.at("verification"));
#endif
    if (!report.ok()) {
      entry["ok"] = false;
      return entry;
    }
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
    profile(release, "pack", "begin");
#endif
    auto artifact = pack(engine.view(), library.manifest);
    entry["digest"] = artifact.release.digest.hex();
    entry["bytes"] = artifact.bytes.size();
    catalog.push_back(artifact.release);
    artifacts.push_back(std::move(artifact));
    reports.emplace_back(std::move(entry));
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
    profile(release, "pack", "end");
    profile(release, "release", "end");
#endif
  }
#ifdef GRAPHC_CATALOG_DIAGNOSTIC
  profile(0, "build", "end");
#endif
  return Object{{"ok", true}, {"releases", std::move(reports)}};
}

Manifest application() {
  Manifest root{"local.app", Version::parse("1.0.0"), {}, {}};
  for (auto recipe : recipes) {
    auto manifest = Manifest::parse(readRecipe(recipe).at("manifest"));
    root.dependencies.try_emplace(manifest.name, Range::parse("^3.0.0"));
  }
  return root;
}

} // namespace graphc::api::standard
