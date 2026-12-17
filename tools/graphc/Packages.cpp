#include "Build.h"
#include "Selection.h"

namespace graphc {
namespace {
using namespace packages;

[[noreturn]] void usage() {
  throw Error("usage", "invalid package command or options, see graphc package --help");
}

Value sourceCommand(int argc, char **argv, bool remote) {
  auto *source = pathArgument(argv[3]);
  const char *config = nullptr, *directory = remote ? nullptr : source, *id = nullptr;
  bool loopback = false;
  for (int i = 4; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (remote && !loopback && flag == "--allow-loopback")
      loopback = true;
    else if (flag == "--store" && remote && !directory && i + 1 < argc)
      directory = pathArgument(argv[++i]);
    else if (flag == "--index" && remote && !id && i + 1 < argc)
      id = pathArgument(argv[++i]);
    else if (flag == "--config" && !config && i + 1 < argc)
      config = pathArgument(argv[++i]);
    else
      usage();
  }
  if (remote && (!directory || !id))
    usage();
  auto index = remote ? fetch(source, Digest::parse(id), directory, loopback)
                      : indexDirectory(directory);
  auto policy = index.config(directory);
  if (config)
    writeExclusive(config, json(policy) + "\n");
  return Object{
      {"index", index.digest.hex()}, {"count", index.count}, {"config", std::move(policy)}};
}

Value packCommand(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                  const Manifest &manifest, const char *directory) {
  auto artifact = pack(snapshot, manifest);
  Engine engine(store, snapshot, options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report = verify(engine, options.policy, options.jobs);
  auto result = report.value(engine).object();
  if (report.ok()) {
    storeArtifact(directory, artifact);
    result["release"] = artifact.release.value();
    result["bytes"] = artifact.bytes.size();
    result["file"] = artifact.release.digest.hex() + ".gcp";
  }
  return result;
}

Value apply(Session &session, bool update, bool preview, const Selection &view, Object args) {
  std::string_view operation = update ? "graph.package_update" : "graph.package_install";
  if (preview) {
    if (view.branch)
      args["branch"] = *view.branch;
    return session.call(operation, args);
  }
  auto draft = session.call("graph.begin", Object{{"branch", view.branch.value_or("main")}});
  auto tx = draft.at("tx");
  args["tx"] = tx;
  args["preview"] = false;
  auto result = session.call(operation, args).object();
  if (!result.at("ok").boolean() || result.at("unchanged").boolean()) {
    session.call("graph.abort", Object{{"tx", tx}});
    result["staged"] = false;
    return result;
  }
  auto committed = session.call("graph.commit", Object{{"tx", tx}});
  result["ok"] = committed.at("ok");
  if (const auto *id = committed.find("committed"))
    result["committed"] = *id;
  result["publication"] = std::move(committed);
  return result;
}
} // namespace

Value packageCommand(int argc, char **argv) {
  if (argc < 4)
    usage();
  std::string_view command(argv[2]);
  if (command == "index" || command == "fetch")
    return sourceCommand(argc, argv, command == "fetch");
  bool packing = command == "pack", resolving = command == "resolve",
       locking = command == "lock";
  bool changing = command == "install" || command == "update";
  if (!packing && !resolving && !locking && !changing && command != "status")
    usage();
  auto file = resolving ? ":memory:" : pathArgument(argv[3]);
  const char *manifest = nullptr, *locked = nullptr, *output = nullptr, *review = nullptr;
  bool preview = false;
  std::vector<char *> common{argv[0]};
  Selection view;
  for (int i = resolving ? 3 : 4; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (!resolving && view.consume(i, argc, argv)) {
      if (changing && view.number)
        usage();
    } else if (flag == "--manifest" && (packing || resolving || changing) && !manifest &&
               i + 1 < argc)
      manifest = pathArgument(argv[++i]);
    else if (flag == "--locked" && (resolving || changing) && !locked && i + 1 < argc)
      locked = pathArgument(argv[++i]);
    else if (flag == "--if-review" && changing && !review && i + 1 < argc)
      review = pathArgument(argv[++i]);
    else if (((flag == "--store" && packing) ||
              (flag == "--out" && (resolving || locking))) &&
             !output && i + 1 < argc)
      output = pathArgument(argv[++i]);
    else if (changing && flag == "--preview" && !preview)
      preview = true;
    else if (changing || packing || (resolving && flag == "--packages"))
      collectOption(common, i, argc, argv);
    else
      usage();
  }
  if ((packing && (!manifest || !output)) ||
      ((resolving || command == "install") && !manifest && !locked))
    usage();
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, nullptr,
                               nullptr, false, changing || resolving);
  if ((changing || resolving) && !options.sources)
    throw Error("usage", "expected --packages FILE with reviewed sources");
  if (changing && options.access != Access::Specification)
    throw Error("protected", "package transitions require --allow-spec-changes");
  Object args;
  if (manifest)
    args["manifest"] = optionDocument(manifest, "manifest");
  if (locked)
    args["lock"] = optionDocument(locked, "lockfile");
  if (review)
    args["if_review"] = Digest::parse(review).hex();
  if (!resolving && command != "install" && !std::filesystem::is_regular_file(file))
    throw Error("database", "expected an existing graph store");
  Store store(file);
  if (packing)
    return packCommand(store, view.select(store), options,
                       Manifest::parse(args.at("manifest")), output);
  Session session(store, std::move(options));
  if (changing)
    return apply(session, command == "update", preview, view, std::move(args));
  Value result;
  if (resolving)
    result = session.call("graph.package_resolve", args);
  else {
    auto snapshot = view.select(store);
    auto state = installed(snapshot);
    if (!locking) {
      auto status = state ? state->describe() : Object{{"installed", false}};
      status["commit"] = snapshot.id();
      status["snapshot"] = snapshot.digest().hex();
      return status;
    }
    if (!state)
      throw Error("lockfile", "no installation on selected snapshot");
    result =
        Object{{"lock", state->lock.value()}, {"lock_digest", state->lock.digest().hex()}};
  }
  if (output)
    writeExclusive(output, json(result.at("lock")) + "\n");
  return result;
}
} // namespace graphc
