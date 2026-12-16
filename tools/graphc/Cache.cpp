#include "../Options.h"
#include "graphc/Cache/Exchange.h"

namespace graphc {
namespace {
Value publish(int argc, char **argv) {
  if (!std::filesystem::is_regular_file(argv[3]))
    throw Error("database", "cache export requires an existing store");
  auto options = launchOptions(argc, argv, 7);
  if (options.cache == CacheMode::Disabled)
    throw Error("options", "export requires the cache");
  Store store(argv[3]);
  Engine engine(store, store.head(), CacheMode::LookupOnly);
  registerVerification(engine, options.target, options.runner, options.solver);
  for (auto &[id, node] : engine.view().nodes()) {
    auto include = [&](std::string_view name) {
      try {
        engine.run(name, id);
      } catch (const Error &e) {
        if (e.code != "cache_miss")
          throw;
      }
    };
    switch (node->kind) {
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
  return CacheExchange::publish(engine, argv[4], argv[6]);
}
} // namespace

Value cacheCommand(int argc, char **argv) {
  std::string_view op = argv[2];
  if (op == "keygen" && argc == 4)
    return Object{{"worker", CacheExchange::createWorker(argv[3]).hex()}};
  if (op == "export" && argc >= 7 && std::string_view(argv[5]) == "--sign")
    return publish(argc, argv);
  if (op == "clear" && argc == 5 && std::string_view(argv[4]) == "--all") {
    if (!std::filesystem::is_regular_file(argv[3]))
      throw Error("database", "cache clearing requires an existing store");
    Store store(argv[3]);
    return Object{{"removed", CacheExchange::clear(store)}};
  }
  if (op == "import" && argc == 8 && std::string_view(argv[6]) == "--trust") {
    auto worker = Digest::parse(argv[7]), manifest = Digest::parse(argv[5]);
    Store store(argv[3]);
    return CacheExchange::ingest(store, argv[4], manifest, worker);
  }
  throw Error("usage", "graphc cache keygen KEY | export DB DIR --sign KEY [options] | "
                       "import DB DIR MANIFEST --trust WORKER | clear DB --all");
}
} // namespace graphc
