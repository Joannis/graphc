#include "../Options.h"
#include "Build.h"
#include "graphc/Verification/Library.h"

namespace graphc {
namespace {
using namespace packages;

// Only the authoring input is embedded. The worker, package reader and
// verifier see the same graph as they would for any other local library.
constexpr std::string_view recipes[] = {
#include "Standard.inc"
};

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
    auto source = parseJSON(recipe);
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

Value buildLibraries(const SessionOptions &options, const char *directory,
                     const char *config) {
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
    LibrarySource library(parseJSON(recipe));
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
} // namespace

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
