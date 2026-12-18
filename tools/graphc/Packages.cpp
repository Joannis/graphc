#include "../../lib/API/WorkspaceFiles.h"
#include "../../lib/Runtime/Native.h"
#include "../Project.h"
#include "Build.h"
#include "Selection.h"
#include "graphc/Packages/Native.h"
#include <algorithm>

namespace graphc {
namespace {
using namespace packages;

[[noreturn]] void usage() {
  throw Error("usage", "invalid package command or options, see graphc package --help");
}

// An explicit local operator action. No build, preview or MCP request can
// invoke the host compiler on a package-supplied source.
Value adapterCommand(int argc, char **argv) try {
  namespace fs = std::filesystem;
  namespace ws = api::workspace_graph;
  auto name = std::string(pathArgument(argv[3]));
  fs::path workspace, output;
  std::optional<Digest> pin;
  std::vector<std::string> includes;
  Array libraries;
  for (int i = 4; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (++i == argc)
      usage();
    auto value = pathArgument(argv[i]);
    if (flag == "--workspace" && workspace.empty())
      workspace = fs::canonical(value);
    else if (flag == "--out" && output.empty())
      output = fs::absolute(value);
    else if (flag == "--if-source" && !pin)
      pin = Digest::parse(value);
    else if (flag == "--include" || flag == "--library-dir") {
      auto dir = fs::canonical(value);
      if (!fs::is_directory(dir))
        throw Error("adapter", "expected an operator-selected directory");
      if (flag == "--include")
        includes.push_back(dir.string());
      else if (libraries.size() < 8)
        libraries.emplace_back(dir.string());
      else
        throw Error("adapter", "at most eight library directories");
    } else
      usage();
  }
  if (output.empty())
    usage();
  if (workspace.empty())
    workspace = Project::discover({}).root;
  ws::Files files({workspace, {}});
  auto project = files.document(ws::Descriptor);
  if (!project || !ws::Project::parse(*project).members.contains(name))
    throw Error("workspace", "unknown workspace member " + name);
  auto member = files.load(name);
  auto source = files.adapterSource(member);
  auto &recipe = member.adapter;
  if (pin && pin->hex() != recipe.at("sha256"))
    throw Error("conflict", "declared adapter source changed");
  auto &m = member.manifest;
  auto &contract = m.native.isNull() ? m.transport : m.native;
  auto &targets = contract.at("targets").array();
  if (std::ranges::find(targets, Value(Target::native().triple)) == targets.end())
    throw Error("adapter", "native target is outside the package contract");
  auto symbol = m.native.isNull()
                    ? "graphc_transport"
                    : host::providerSymbol(contract.at("abi") == BufferedNativeABI,
                                           recipe.at("id").string());
  auto sha = host::compileAdapter(source, output, includes, symbol);
  return Object{{"object", output.string()},
                {"sha256", sha.hex()},
                {"libraries", recipe.at("libraries")},
                {"library_dirs", std::move(libraries)}};
} catch (const std::filesystem::filesystem_error &e) {
  throw Error("adapter", e.what());
}

Value workspaceCommand(int argc, char **argv, std::string_view command) try {
  namespace fs = std::filesystem;
  std::vector<char *> common{argv[0]};
  Object args;
  fs::path workspace, output;
  bool edit = command == "add" || command == "upgrade";
  auto put = [&](std::string key, Value value) {
    if (!args.emplace(std::move(key), std::move(value)).second)
      usage();
  };
  for (int i = 3; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--workspace" && workspace.empty() && i + 1 < argc)
      workspace = pathArgument(argv[++i]);
    else if (flag == "--build-dir" && output.empty() && i + 1 < argc)
      output = pathArgument(argv[++i]);
    else if ((flag == "--member" || (edit && flag == "--to")) && i + 1 < argc)
      put("member", pathArgument(argv[++i]));
    else if (flag == "--if-review" && i + 1 < argc)
      put("if_review", Digest::parse(pathArgument(argv[++i])).hex());
    else if (flag == "--range" && edit && i + 1 < argc)
      put("range", pathArgument(argv[++i]));
    else if (flag == "--version" && command == "init" && i + 1 < argc)
      put("version", pathArgument(argv[++i]));
    else if (flag == "--locked" || flag == "--verbose" || flag == "--include-lock")
      put(flag == "--locked" ? "locked" : (flag == "--verbose" ? "verbose" : "include_lock"),
          true);
    else if (!flag.starts_with("-") && command == "init")
      put("name", flag);
    else if (!flag.starts_with("-") && edit) {
      auto at = flag.find('@');
      put("dependency", flag.substr(0, at));
      if (at != flag.npos)
        put("range", flag.substr(at + 1));
    } else if (!flag.starts_with("-") && (command == "test" || command == "preview"))
      put("member", flag);
    else
      collectOption(common, i, argc, argv);
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, nullptr,
                               nullptr, false, true);
  if (workspace.empty())
    workspace = Project::discover({}).root;
  else {
    if (command == "init")
      fs::create_directories(workspace);
    workspace = fs::canonical(workspace);
  }
  if (output.empty())
    output = workspace / ".graphc" / "workspace";
  else {
    output = fs::absolute(output).lexically_normal();
    fs::create_directories(output.parent_path());
  }
  options.workspace = PackageWorkspace{workspace, output};
  // Explicit local package commands can only write the workspace recipe,
  // portable pins and build outputs. No application store is opened.
  options.access = Access::Specification;
  Store scratch(":memory:");
  Session session(scratch, std::move(options));
  return session.call("graph.package_" + std::string(command), args);
} catch (const std::filesystem::filesystem_error &e) {
  throw Error("workspace", e.what());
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
  if (argc < 3)
    usage();
  std::string_view command(argv[2]);
  if (command == "init" || command == "build" || command == "test" || command == "preview" ||
      command == "add" || command == "upgrade" || command == "audit")
    return workspaceCommand(argc, argv, command);
  if (argc < 4)
    usage();
  if (command == "adapter")
    return adapterCommand(argc, argv);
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
