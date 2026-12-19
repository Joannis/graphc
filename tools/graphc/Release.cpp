#include "Release.h"
#include "Selection.h"
#include "graphc/Graph/Archive.h"

namespace graphc::release {
namespace {
using exchange::Role;
constexpr auto Usage =
    "graphc release pack DB DIR --sign KEY --root UUID --if-review DIGEST [view] [options] | "
    "show DIR RELEASE --trust WORKER | verify DIR RELEASE --trust WORKER [--audit] [options]";

Digest field(const Value &data, std::string_view name) {
  return Digest::parse(data.at(name).string());
}

void writeSnapshot(const Snapshot &source, Digest expected, const Path &directory) {
  auto path = directory / expected.hex();
  try {
    if (writeArchive(source, path) != expected)
      throw Error("nonreproducible", "archive changed after review");
  } catch (const Error &e) {
    // Another writer may already have published this exact archive.
    if (e.code != "archive_io" || !std::filesystem::exists(path))
      throw;
    Store reader(":memory:");
    auto copy = readArchive(reader, path, expected);
    if (copy.content.digest() != source.digest())
      throw Error("nonreproducible", "conflicting release archive");
  }
}

Object pack(int argc, char **argv) {
  if (argc < 11)
    throw Error("usage", Usage);
  Path database(pathArgument(argv[3])), directory(pathArgument(argv[4])), key;
  Selection view;
  std::optional<Digest> approved;
  std::optional<NodeID> root;
  std::vector<char *> common{argv[0]};
  for (int i = 5; i < argc; ++i) {
    auto flag = std::string_view(argv[i]);
    if (flag == "--sign" && key.empty() && i + 1 < argc)
      key = pathArgument(argv[++i]);
    else if (flag == "--if-review" && !approved && i + 1 < argc)
      approved = Digest::parse(argv[++i]);
    else if (flag == "--root" && !root && i + 1 < argc)
      root = NodeID::parse(argv[++i]);
    else if (!view.consume(i, argc, argv))
      collectOption(common, i, argc, argv);
  }
  bool verbose = false;
  auto options = launchOptions(int(common.size()), common.data(), 1, &verbose);
  if (!approved || !root || key.empty() || !std::filesystem::is_regular_file(database) ||
      options.cache != CacheMode::Persistent)
    throw Error("usage", Usage);
  Store store(database.string());
  auto snapshot = view.select(store);
  Engine engine(store, snapshot, CacheMode::LookupOnly);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto selected = plan(engine, options, *root);
  if (selected.review() != *approved)
    throw Error("conflict", "stale release review", root->str());
  auto batch = CacheExchange::publish(engine, directory, key);
  auto issuer = field(batch, "worker");
  writeSnapshot(snapshot, field(selected.manifest, "archive"), directory);
  auto descriptor = Object{{"plan", selected.manifest},
                           {"review", approved->hex()},
                           {"batch", batch.at("manifest")}};
  // Publish the signed descriptor last. Only its digest can select a release.
  auto id = exchange::attest(directory, Role::Release, descriptor, key, issuer);
  Bundle bundle{id, issuer, field(batch, "manifest"), *approved,
                std::move(selected.manifest)};
  auto result = bundle.describe();
  result["stats"] = statistics(engine, verbose);
  result["records"] = batch.at("records");
  result["commit"] = snapshot.id();
  return result;
}
} // namespace

Bundle Bundle::open(const Path &directory, Digest id, Digest issuer) {
  auto message = exchange::openAttestation(directory, Role::Release, id, issuer);
  auto &manifest = message.at("plan");
  auto review = field(message, "review");
  if (message.object().size() != 3 || manifest.at("format") != Format ||
      hash(Format, encode(manifest)) != review)
    throw Error("attestation", "inconsistent release plan");
  return {id, issuer, field(message, "batch"), review, manifest};
}
NodeID Bundle::entry() const { return NodeID::parse(manifest.at("entry").string()); }
Object Bundle::describe() const {
  return Object{{"format", exchange::format(Role::Release)},
                {"release", id.hex()},
                {"issuer", issuer.hex()},
                {"batch", batch.hex()},
                {"review", review.hex()},
                {"plan", manifest}};
}

void Bundle::checkEnvironment(const SessionOptions &options) const {
  if (manifest.at("runner") != options.runner.identity() ||
      manifest.at("target") != options.target.identity() ||
      manifest.at("semantics") != SemanticsVersion || options.grants ||
      field(manifest, "policy") != hash("release-policy/1", encode(options.policy.value())))
    throw Error("release_environment", "target, runner, semantics or operator policy differ");
}
void Bundle::check(const Plan &actual) const {
  if (actual.review() != review || actual.manifest != manifest)
    throw Error("nonreproducible", "program, object set or evidence differs from release",
                entry().str());
}

Plan checkInstalled(Engine &engine, const SessionOptions &options, const Bundle &bundle) {
  bundle.checkEnvironment(options);
  if (engine.view().digest() != field(bundle.manifest, "snapshot"))
    throw Error("snapshot_mismatch", "installed graph differs from release");
  registerVerification(engine, options.target, options.runner, options.solver);
  auto selected = plan(engine, options, bundle.entry());
  bundle.check(selected);
  return selected;
}

Object install(const Bundle &bundle, const Path &directory, Store &store,
               const SessionOptions &options, bool audit, bool verbose) {
  bundle.checkEnvironment(options);
  auto archiveID = field(bundle.manifest, "archive");
  auto imported = readArchive(store, directory / archiveID.hex(), archiveID);
  auto graph = imported.draft.preview();
  if (graph.digest() != field(bundle.manifest, "snapshot"))
    throw Error("snapshot_mismatch", "archive does not contain the signed snapshot");
  auto result = bundle.describe();
  if (audit) {
    // Complete the independent check before importing any executable
    // object or observation. The audit must match the signed plan too.
    Engine fresh(store, graph, CacheMode::Disabled);
    checkInstalled(fresh, options, bundle);
    result["audit_stats"] = statistics(fresh, verbose);
  }
  auto receipt =
      CacheExchange::ingest(store, directory, bundle.batch, bundle.issuer, graph.digest());
  Engine validated(store, graph, CacheMode::LookupOnly);
  checkInstalled(validated, options, bundle);
  result["stats"] = statistics(validated, verbose);
  result["records"] = receipt.at("records");
  result["audited"] = audit;
  result["committed"] = imported.draft.commit().id();
  result["ok"] = true;
  return result;
}

Value command(int argc, char **argv) {
  if (argc >= 3 && std::string_view(argv[2]) == "pack")
    return pack(argc, argv);
  if (argc < 7 || std::string_view(argv[5]) != "--trust")
    throw Error("usage", Usage);
  auto operation = std::string_view(argv[2]);
  Path directory(pathArgument(argv[3]));
  auto id = Digest::parse(argv[4]), issuer = Digest::parse(argv[6]);
  if (operation == "show" && argc == 7)
    return Bundle::open(directory, id, issuer).describe();
  if (operation != "verify")
    throw Error("usage", Usage);
  bool audit = false, verbose = false;
  std::vector<char *> common{argv[0]};
  for (int i = 7; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--audit" && !audit)
      audit = true;
    else
      collectOption(common, i, argc, argv);
  }
  auto options = launchOptions(int(common.size()), common.data(), 1, &verbose);
  if (options.cache != CacheMode::Persistent)
    throw Error("usage", "select --audit to independently rebuild a release");
  auto bundle = Bundle::open(directory, id, issuer);
  Store store(":memory:");
  auto result = install(bundle, directory, store, options, audit, verbose);
  result.erase("committed");
  return result;
}
} // namespace graphc::release
