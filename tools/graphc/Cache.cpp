#include "Selection.h"
#include "graphc/Cache/Exchange.h"
#include "graphc/Semantics/Module.h"

namespace graphc {
using CacheScope = CacheExchange::Scope;
namespace {
Value publish(int argc, char **argv, CacheScope scope) {
  if (!std::filesystem::is_regular_file(argv[3]))
    throw Error("database", "cache export requires an existing store");
  ReadOptions read;
  auto options = read.parse(argc, argv, 7);
  if (options.cache == CacheMode::Disabled)
    throw Error("options", "export requires the cache");
  Store store(argv[3]);
  auto source = read.view.select(store);
  Engine engine(store, read.view.project(source), CacheMode::LookupOnly);
  registerVerification(engine, options.target, options.runner, options.solver);
  if (read.requirePolicy) {
    // Export has no authority to run code or discharge missing obligations.
    // Check the requested policy entirely from existing reusable evidence.
    auto report = verify(engine, options.policy, options.jobs);
    if (!report.ok()) {
      auto denied = report.value(engine, read.verbose).object();
      denied["triple"] = options.target.triple;
      read.view.describe(denied, source);
      return denied;
    }
  }
  auto collect = [&](NodeID id, std::string_view name) {
    try {
      engine.run(name, id);
    } catch (const Error &e) {
      if (e.code != "cache_miss")
        throw;
    }
  };
  // Look up candidate data roots by UUID. This also covers unused
  // declarations without materializing opaque fixture chunks.
  if (scope == CacheScope::All)
    for (auto id : engine.view().select({NodeKind::Constant}))
      collect(id, "constant_value");
  auto roots =
      scope == CacheScope::TestsOnly
          ? engine.view().select({NodeKind::Test})
          : engine.view().select({NodeKind::Module, NodeKind::Function, NodeKind::Type,
                                  NodeKind::Test, NodeKind::Contract, NodeKind::Proof});
  for (auto id : roots) {
    const auto &node = engine.view().at(id);
    auto include = [&](std::string_view name) { collect(id, name); };
    switch (node.kind) {
    case NodeKind::Module:
      if (Module::accepts(node))
        include("check_module");
      break;
    case NodeKind::Type:
      if (TypeDefinition::accepts(node))
        include("type_layout");
      break;
    case NodeKind::Function:
      include("type_check");
      include("mlir");
      include("llvm_ir");
      include("compile");
      include("reproduce");
      break;
    case NodeKind::Test:
      include("run_test");
      break;
    case NodeKind::Contract:
      include("verify_contract");
      break;
    case NodeKind::Proof:
      include("verify_proof");
      break;
    default:
      break;
    }
  }
  auto result = CacheExchange::publish(engine, argv[4], argv[6], scope).object();
  if (scope == CacheScope::TestsOnly)
    result["tests_only"] = true;
  result["target"] = options.target.triple;
  read.view.describe(result, source);
  if (read.requirePolicy) {
    result["ok"] = true;
    options.policy.identify(result, "verified_policy");
  }
  if (read.verbose || read.requirePolicy)
    result["stats"] = statistics(engine, read.verbose);
  return result;
}
} // namespace

Value cacheCommand(int argc, char **argv) {
  std::string_view op = argv[2];
  auto scope = CacheScope::All;
  if ((op == "export" || op == "import") &&
      std::string_view(argv[argc - 1]) == "--tests-only") {
    scope = CacheScope::TestsOnly;
    --argc;
  }
  if (argc >= 4)
    pathArgument(argv[3]);
  if (argc >= 5 && (op == "export" || op == "import"))
    pathArgument(argv[4]);
  if (argc >= 7 && op == "export")
    pathArgument(argv[6]);
  if (op == "keygen" && argc == 4)
    return Object{{"worker", CacheExchange::createWorker(argv[3]).hex()}};
  if (op == "export" && argc >= 7 && std::string_view(argv[5]) == "--sign")
    return publish(argc, argv, scope);
  if (op == "clear" && argc == 5 && std::string_view(argv[4]) == "--all") {
    if (!std::filesystem::is_regular_file(argv[3]))
      throw Error("database", "cache clearing requires an existing store");
    Store store(argv[3]);
    return Object{{"removed", CacheExchange::clear(store)}};
  }
  if (op == "import" &&
      (argc == 8 || (argc == 10 && std::string_view(argv[8]) == "--expect-snapshot")) &&
      std::string_view(argv[6]) == "--trust") {
    auto worker = Digest::parse(argv[7]), manifest = Digest::parse(argv[5]);
    std::optional<Digest> snapshot;
    if (argc == 10)
      snapshot = Digest::parse(argv[9]);
    Store store(argv[3]);
    auto result =
        CacheExchange::ingest(store, argv[4], manifest, worker, snapshot, scope).object();
    if (scope == CacheScope::TestsOnly)
      result["tests_only"] = true;
    return result;
  }
  throw Error("usage",
              "graphc cache keygen KEY | export DB DIR --sign KEY [options] [--tests-only] | "
              "import DB DIR MANIFEST --trust WORKER [--expect-snapshot DIGEST] "
              "[--tests-only] | clear DB --all");
}
} // namespace graphc
