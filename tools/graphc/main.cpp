#include "Application.h"
#include "Build.h"
#include "Console.h"
#include "Deployment.h"
#include "Release.h"
#include "Selection.h"
#include "graphc/API/JSON.h"
#include "graphc/API/Session.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Async.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Runtime/Service.h"
#include "graphc/Semantics/Flow.h"
#include "graphc/Semantics/Tasks.h"
#include "graphc/Verification/Verification.h"
#include <sodium.h>
#include <sqlite3.h>
#include <string_view>
#include <z3.h>

namespace graphc {
Value cacheCommand(int argc, char **argv);
Value packageCommand(int argc, char **argv);
Value initCommand(int argc, char **argv);
Value standardCommand(int argc, char **argv);
Value snapshotCommand(int argc, char **argv);
Value smtCommand(int argc, char **argv);
Value certificateCommand(int argc, char **argv);
Value oneShot(int argc, char **argv);
int serveCLI(int argc, char **argv);
int liveCLI(int argc, char **argv);
int asyncCLI(int argc, char **argv);
} // namespace graphc
namespace {
using namespace graphc;

Value help(std::string_view command = {}) {
  Object commands{
      {"version", "graphc version"},
      {"init",
       "graphc init [DIR] [--template command|service|tasks [--name NAME] [--checked]] "
       "[--jobs 1..16] "
       "[--no-cache]"},
      {"add", "graphc add NAME[@RANGE]... [--packages FILE] [--preview | --if-review DIGEST] "
              "[--project DIR]"},
      {"install", "graphc install [--locked] [--packages FILE] [--preview | --if-review "
                  "DIGEST] [--project DIR]"},
      {"test", "graphc test [--locked] [--packages FILE] [--project DIR] [options]"},
      {"obligations", "graphc obligations [--locked] [--packages FILE] [--project DIR] "
                      "[--verbose] [options]"},
      {"tools", "graphc tools [graph.METHOD|stdlib.METHOD]"},
      {"describe", "graphc describe TOPIC|graph.METHOD|stdlib.METHOD"},
      {"demo", "graphc demo DB [--no-cache] [--object NEW_FILE]"},
      {"build", "graphc build [DB] [--target TRIPLE] [--root UUID | --entry NAME] [--out "
                "NEW_DIR | --library NEW_DIR [--bind swift] | --wasm NEW_DIR | "
                "--webgpu NEW_DIR | "
                "[--service] [--native FILE] --exe "
                "NEW_FILE] [--shapes JSON] [--expect-interface DIGEST] [--module UUID] "
                "[view] [options]"},
      {"run", "graphc run [DB] [--root UUID | --entry NAME] [--expect-interface DIGEST] "
              "[--module UUID] [view] "
              "[options] [--capabilities FILE [--record NEW_FILE] | --replay FILE] [--stdin] "
              "[--stream [--lines] [--chunk-bytes N]] [--stdout] [--device NAME] [--if-plan "
              "DIGEST] [-- ARG ...]"},
      {"verify", "graphc verify DB [--target TRIPLE] [--module UUID] [view] [options]"},
      {"certificate", "graphc certificate DB CONTRACT NEW_FILE [view] [--no-cache] "
                      "[--solver-ms N] [--solver-rlimit N]"},
      {"smt", "graphc smt DB NEW_DIR [--root UUID] [view] [--no-cache]"},
      {"session", "graphc session DB [options] < requests.jsonl"},
      {"async", "graphc async DB --root UUID [--state JSON] [--branch NAME] [--interactive] "
                "[options]"},
      {"live",
       "graphc live DB (--root UUID [--state JSON] [--check UUID] [--branch NAME] "
       "[--checkpoint NAME] | --resume NAME [--rebind HEAD]) [--live-store DB] "
       "[--follow] [--listen 127.0.0.1:PORT [--clients N] [--io-ms N] [--drain-ms N]] "
       "[options] < events.jsonl"},
      {"call",
       "graphc call DB graph.METHOD|stdlib.METHOD [--args JSON] [options] [< args.json]"},
      {"preview", "graphc preview DB [options] < changes.json"},
      {"apply", "graphc apply DB [options] < changes.json"},
      {"stdlib",
       Array{"graphc stdlib list [PACKAGE]",
             "graphc stdlib build DIR [--config NEW_FILE] [--jobs 1..16] [--no-cache]"}},
      {"package",
       Array{"graphc package init NAME [--version VERSION] [--workspace DIR]",
             "graphc package build [--locked] [--if-review DIGEST] [workspace options]",
             "graphc package test|preview [MEMBER] [workspace options]",
             "graphc package add NAME[@RANGE] [--to MEMBER] [--if-review DIGEST] [workspace "
             "options]",
             "graphc package upgrade [NAME[@RANGE] [--to MEMBER]] [--if-review DIGEST] "
             "[workspace options]",
             "graphc package audit [workspace options]",
             "graphc package adapter NAME --out NEW_OBJECT [--workspace DIR] "
             "[--if-source SHA256] [--include DIR] [--library-dir DIR]",
             "Workspace options include --workspace DIR --build-dir DIR --packages FILE "
             "--include-lock --verbose --no-cache --jobs N. Add and upgrade preview unless "
             "--if-review is supplied.",
             "graphc package pack DB --manifest FILE --store DIR [view] [options]",
             "graphc package index DIR [--config NEW_FILE]",
             "graphc package fetch DIR_OR_HTTPS --index DIGEST --store DIR [--config "
             "NEW_FILE] [--allow-loopback]",
             "graphc package resolve --packages FILE [--manifest FILE] [--locked FILE] "
             "[--out NEW_LOCK]",
             "graphc package status DB [view]",
             "graphc package lock DB [view] [--out NEW_LOCK]",
             "graphc package install|update DB --packages FILE --allow-spec-changes "
             "[--manifest FILE] "
             "[--locked FILE] [--branch NAME] [--preview] [--if-review DIGEST] [options]"}},
      {"snapshot", Array{"graphc snapshot export DB NEW_FILE [--module UUID] [view]",
                         "graphc snapshot import DB FILE [--branch NAME] [--expect DIGEST] "
                         "[--compose] [--allow-spec-changes] [options]"}},
      {"deploy", deploy::usage()},
      {"release",
       Array{"graphc release pack DB DIR --sign KEY --root UUID --if-review DIGEST [view] "
             "[options]",
             "graphc release show DIR RELEASE --trust WORKER",
             "graphc release verify DIR RELEASE --trust WORKER [--audit] [options]"}},
      {"cache",
       Array{"graphc cache keygen NEW_KEY",
             "graphc cache export DB DIR --sign KEY [--target TRIPLE] [--module "
             "UUID] [view] [options] [--tests-only]",
             "graphc cache import DB DIR MANIFEST --trust WORKER [--expect-snapshot DIGEST] "
             "[--tests-only]",
             "graphc cache clear DB --all"}}};
  if (command.empty())
    return Object{{"commands", std::move(commands)},
                  {"help", "graphc COMMAND --help"},
                  {"exit_codes", Object{{"0", "success"},
                                        {"1", "command error"},
                                        {"2", "unmet policy or failed operation"}}}};
  auto selected = commands.find(command);
  if (selected == commands.end())
    throw Error("usage", "unknown command");
  Object result{{"usage", std::move(selected->second)}};
  if (command == "build" || command == "run" || command == "init" || command == "test" ||
      command == "add" || command == "install" || command == "obligations")
    result["application"] =
        "Start with graphc init --template command, service or tasks. Add --checked for "
        "graphc.app/2 and inspect drafts with graphc obligations. Discover graphc.app.json "
        "or "
        "select --project DIR. Use --packages FILE or GRAPHC_PACKAGES for external catalogs. "
        "Build with optional --locked, --native FILE or --adapters FILE [--include DIR] "
        "[--library-dir DIR]. Run a worker step by default. Launch a child with graphc run "
        "--standalone -- ARGS, including an explicit --listen endpoint for services.";
  if (command == "init")
    result["setup"] =
        "Create a local GraphC project and verify the bundled standard library "
        "under the tested policy. Reuse an existing project lock without upgrading.";
  if (command == "call" || command == "stdlib")
    result["discovery"] = "After installation, use graph.describe with topic stdlib and "
                          "stdlib.find with a semantic request.";
  if (command == "build")
    result["wasm"] = "Use graphc build --wasm --locked for a project or graphc build DB "
                     "--root UUID --wasm NEW_DIR. Use --webgpu in place of --wasm for a "
                     "checked GPU batch. Supply --shapes JSON for a symbolic tensor root.";
  if (command == "build")
    result["reproducible"] =
        "Use graphc build --reproducible for a locked, cache-disabled native source build "
        "and receipt. Use graphc build --verify-build FILE to rebuild and compare its "
        "receipt.";
  if (command == "build")
    result["service"] = "Use graphc build [DB] --service --exe NEW_FILE for a TCP event "
                        "handler. DB defaults to the current project in this mode. "
                        "The executable needs an explicit --listen IP:PORT grant.";
  if (command == "build")
    result["native"] =
        "Use --native FILE to pin command adapters or a service transport. "
        "Supply --grant NAME and --option NAME /absolute/path at launch as "
        "declared. --probe FILE runs real command effects in supervised children. "
        "--adapter-policy FILE requires operator-supplied observations. See "
        "graph.describe topics native and adapter_conformance.";
  if (command == "preview" || command == "apply")
    result["input"] = "Read a graph.preview changes batch or a graph.refactor steps plan. "
                      "Set equivalence to true on a plan to require a proof. "
                      "Pin the preview digest with if_review when applying. "
                      "On verification rejection inspect results[].details (test arguments, "
                      "expected/actual or counterexamples where available), not only diagnostics.";
  if (command == "run")
    result["stream"] =
        "Use --stream --stdin with one initial state argument. A (mut<State>, i64, bool) -> "
        "bool entry receives page number and draining flag. Return true until the last "
        "drain. --lines keeps LF-delimited records intact.";
  if (command == "async") {
    result["options"] = launchFlags(false);
    result["events"] =
        "Run a verified graphc.async/1 tree until completion. With --interactive "
        "use one JSON object per line containing send (value), poll (milliseconds), status "
        "or cancel.";
  }
  if (command == "live") {
    result["options"] = launchFlags(false);
    result["listener"] =
        "Listen for local JSON lines containing event, optional input and a request_id for "
        "durable hosts. Only stdin can control the supervisor. Send {pause:true}, "
        "{reload:{}}, {pause:false}, or {drain:true}. SIGHUP reloads and SIGTERM drains. "
        "Clients 1..64, io-ms and drain-ms 1..60000.";
    result["persistence"] =
        "Use a separate --live-store DB with --checkpoint NAME or --resume NAME. "
        "Supply a unique request_id per event. Retry the same event or "
        "read {receipt: ID} to recover committed outputs.";
    result["events"] =
        "Read initial state from the first line unless resuming or using --state. Next "
        "send {event: VALUE}, {status: true} or {reload: {}}. With --follow, "
        "check the branch before each event unless pinned is true.";
  }
  if (command == "deploy") {
    auto flags = launchFlags(false);
    std::erase(flags, Value("--no-cache"));
    std::erase(flags, Value("--verbose"));
    result["options"] = std::move(flags);
    result["scope"] = "Operator-selected local directories and pinned fleet. Transfer signed "
                      "records separately between sites. Run reads a JSON object with args "
                      "and optional input on stdin.";
    result["listener"] = "Serve graphc.replica/1 to trusted loopback clients only. "
                         "Send decision, args and optional input in each JSON line. "
                         "Use status, pause or drain on operator stdin. "
                         "Activation is a separate operator command.";
  }
  if (command == "call")
    result["comparison"] = "Use graph.equivalence with id and target or a from commit. "
                           "See graph.describe topic equivalence.";
  if (command == "verify" || command == "build" || command == "cache")
    result["targets"] = Target::triples();
  bool authoring = command == "session" || command == "call" || command == "apply" ||
                   command == "preview" || command == "package";
  bool pinned = command == "build" || command == "run" || command == "verify" ||
                command == "snapshot" || command == "cache" || command == "release";
  if (pinned || command == "smt" || command == "certificate" || command == "package")
    result["view"] = "--branch NAME | --branch=NAME | --snapshot N";
  if (authoring || pinned) {
    auto flags = launchFlags(authoring);
    if (command == "session" || command == "call")
      flags.emplace_back("--capabilities FILE");
    if (command == "session" || command == "call")
      flags.emplace_back("--live-store DB");
    if (command == "session" || command == "call" || command == "package")
      flags.emplace_back("--packages FILE");
    if (command == "cache" || command == "release")
      std::erase(flags, Value("--no-cache"));
    result["options"] = std::move(flags);
  }
  return result;
}

Object demo(int argc, char **argv) {
  CacheMode mode = CacheMode::Persistent;
  std::string objectPath;
  for (int i = 3; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--no-cache")
      mode = CacheMode::Disabled;
    else if (flag == "--object" && i + 1 < argc && objectPath.empty())
      objectPath = pathArgument(argv[++i]);
    else
      throw Error("usage", "graphc demo DB [--no-cache] [--object FILE]");
  }
  Store store(argv[2]);
  auto id = NodeID::named("graphc.demo.double-positive");
  // Test emptiness on the same head that the final compare-and-swap guards.
  auto tx = store.begin();
  auto snapshot = tx.base();
  if (!snapshot.find(id)) {
    if (!snapshot.nodes().empty())
      throw Error("demo", "use an empty store for the demo");
    Value x = Array{"arg", 0};
    tx.put(makeFunction(id, Signature{{Type::I64}, Type::I64},
                        Array{"if", Array{"gt", x, 0}, Array{"mul", x, 2}, 0},
                        Object{{"name", "double_positive"}}));
    tx.put(makeTest(NodeID::named("graphc.demo.example"), id, {21}, 42));
    tx.put(makeContract(NodeID::named("graphc.demo.even"), id, true,
                        Array{"eq", Array{"rem", Array{"result"}, 2}, 0}));
    snapshot = tx.commit();
  }
  auto target = Target::native();
  Engine engine(store, snapshot, mode);
  registerCompiler(engine, target);
  std::string object;
  auto value = Runner::sibling(argv[0]).execute(engine, id, Array{21}, &object);
  engine.event("jit_link");
  auto result = statistics(engine).object();
  result.emplace("node", id.str());
  result.emplace("snapshot", snapshot.digest().hex());
  result.emplace("target", target.triple);
  result.emplace("result", value.integer());
  result.emplace("compilation_reused", engine.stats("compile").reused);
  if (!objectPath.empty()) {
    writeExclusive(objectPath, object);
    result["object"] = hash("blob", object).hex();
  }
  return result;
}

Value verifyStore(int argc, char **argv) {
  ReadOptions read;
  auto options = read.parse(argc, argv, 3);
  if (!std::filesystem::is_regular_file(argv[2]))
    throw Error("database", "verification requires an existing store");
  Store store(argv[2]);
  auto source = read.view.select(store);
  Engine engine(store, read.view.project(source), options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report =
      verify(engine, options.policy, options.jobs).value(engine, read.verbose).object();
  auto baseline = store.predecessor(source);
  reportMutationTests(report, engine.view(), baseline ? &*baseline : nullptr, options);
  read.view.describe(report, source);
  report["triple"] = options.target.triple;
  return report;
}

Value toolDescription(std::string_view name) {
  for (auto &tool : Session::tools())
    if (tool.at("name").string() == name)
      return std::move(tool);
  throw Error("operation", "unknown graph operation");
}

Value command(int argc, char **argv, std::optional<std::string> &raw) {
  if (argc == 2 &&
      (std::string_view(argv[1]) == "version" || std::string_view(argv[1]) == "--version")) {
    auto target = Target::native();
    auto identity = target.identity();
    return Object{{"graphc", GRAPHC_VERSION},
                  {"llvm", identity.at("llvm")},
                  {"mlir", identity.at("mlir")},
                  {"object_abi", identity.at("abi")},
                  {"semantics", SemanticsVersion},
                  {"store_schema", Store::SchemaVersion},
                  {"worker_protocol", protocol::Version},
                  {"service_format", ServiceFormat},
                  {"package_format", packages::Manifest::Format},
                  {"flow_format", FlowFormat},
                  {"task_format", TaskFormat},
                  {"async_format", AsyncPlan::Format},
                  {"tensor_format", tensor::Format},
                  {"release_format", exchange::format(exchange::Role::Release)},
                  {"fleet_format", deploy::Format},
                  {"workspace_format", PackageWorkspace::Format},
                  {"test_bytes_format", PackageWorkspace::BytesFormat},
                  {"application_format", ApplicationHost::Format},
                  {"checked_application_format", ApplicationHost::CheckedFormat},
                  {"native_build_receipt_format", NativeBuildReceipt},
                  {"obligations_format", packages::Obligations},
                  {"application_adapters", ApplicationHost::Adapters},
                  {"checked_application_adapters", ApplicationHost::CheckedAdapters},
                  {"obligation_links_format", packages::ObligationLinks},
                  {"approved_resolution_format", packages::ApprovedResolution},
                  {"adapter_format", PackageWorkspace::AdapterFormat},
                  {"native_package_format", packages::Manifest::NativeFormat},
                  {"typed_options_package_format", packages::Manifest::TypedOptionsFormat},
                  {"forwarding_package_format", packages::Manifest::ForwardingFormat},
                  {"typed_options_resolution", packages::TypedOptionsResolution},
                  {"resource_links_format", packages::ResourceLinks},
                  {"resource_resolution_format", packages::ResourceResolution},
                  {"native_abi", packages::NativeABI},
                  {"buffered_native_abi", packages::BufferedNativeABI},
                  {"native_link_format", packages::NativeLinks},
                  {"service_link_format", packages::ServiceLinks},
                  {"transport_abi", packages::TransportABI},
                  {"transport_package_format", packages::Manifest::TransportFormat},
                  {"lock_format", packages::Lockfile::Format},
                  {"capability_format", CapabilityGrants::Format},
                  {"replay_format", ReplayFormat},
                  {"buffered_replay_format", BufferedReplayFormat},
                  {"z3", Z3_get_full_version()},
                  {"libsodium", sodium_version_string()},
                  {"target", target.triple},
                  {"targets", Target::triples()},
                  {"sqlite", sqlite3_libversion()},
                  {"worker_isolation", Runner::isolation()},
                  {"protocol", WireVersion}};
  }
  if (argc >= 3 &&
      (std::string_view(argv[1]) == "build" || std::string_view(argv[1]) == "run"))
    return buildCommand(argc, argv, raw);
  if (argc >= 2 && std::string_view(argv[1]) == "certificate")
    return certificateCommand(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "smt")
    return smtCommand(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "snapshot")
    return snapshotCommand(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "init")
    return initCommand(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "package")
    return packageCommand(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "stdlib")
    return standardCommand(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "deploy")
    return deploy::command(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "release")
    return release::command(argc, argv);
  if (argc >= 3 && std::string_view(argv[1]) == "cache")
    return cacheCommand(argc, argv);
  if (argc >= 3 && std::string_view(argv[1]) == "demo")
    return demo(argc, argv);
  if (argc >= 3 && std::string_view(argv[1]) == "verify")
    return verifyStore(argc, argv);
  if (argc == 2 && std::string_view(argv[1]) == "tools")
    return Object{{"tools", Session::tools()}};
  if (argc == 3 && std::string_view(argv[1]) == "tools")
    return toolDescription(argv[2]);
  if (argc == 3 && std::string_view(argv[1]) == "describe") {
    std::string_view target = argv[2];
    if (target.starts_with("graph.") || target.starts_with("stdlib."))
      return toolDescription(target);
    Store memory(":memory:");
    return Session(memory, {}).call("graph.describe", Object{{"topic", target}});
  }
  if (argc >= 3 &&
      (std::string_view(argv[1]) == "call" || std::string_view(argv[1]) == "apply" ||
       std::string_view(argv[1]) == "preview"))
    return oneShot(argc, argv);
  throw Error(
      "usage",
      "graphc version | tools | describe TOPIC|METHOD | init [DIR] | demo DB | run DB | "
      "build DB | verify DB | "
      "session DB | live DB | async DB | call DB "
      "METHOD | preview DB | apply DB | smt | snapshot | cache | release | deploy | package "
      "| stdlib");
}
} // namespace

int main(int argc, char **argv) {
  try {
    std::string_view op = argc > 1 ? argv[1] : "";
    if (argc == 2 && (graphc::helpFlag(op) || op == "help")) {
      graphc::console::reply(help());
      return 0;
    }
    if (argc == 3 && graphc::helpFlag(argv[2])) {
      graphc::console::reply(help(op));
      return 0;
    }
    bool app = graphc::applicationCommand(argc, argv);
    if (!app && argc >= 3 && op != "tools" && op != "describe" && op != "init" &&
        op != "cache" && op != "snapshot") {
      if (op != "build")
        graphc::pathArgument(argv[2]);
      if (op == "session")
        return graphc::serveCLI(argc, argv);
      if (op == "async")
        return graphc::asyncCLI(argc, argv);
      if (op == "live")
        return graphc::liveCLI(argc, argv);
    }
    std::optional<std::string> raw;
    std::optional<int> childStatus;
    auto result =
        app ? graphc::runApplication(argc, argv, childStatus) : command(argc, argv, raw);
    if (childStatus)
      return *childStatus;
    bool denied = result.find("ok") && !result.at("ok").boolean();
    if (raw && denied)
      return graphc::console::report(result, 2);
    if (raw)
      graphc::console::output(*raw);
    else
      graphc::console::reply(result);
    return denied ? 2 : 0;
  } catch (const graphc::Error &error) {
    return graphc::console::report(graphc::diagnostic(error), 1);
  } catch (const std::exception &error) {
    return graphc::console::report(
        graphc::Object{{"error", "internal"}, {"message", error.what()}}, 1);
  }
}
