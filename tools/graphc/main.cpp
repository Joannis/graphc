#include "Build.h"
#include "Selection.h"
#include "graphc/API/JSON.h"
#include "graphc/API/Session.h"
#include "graphc/Verification/Verification.h"
#include <llvm/Config/llvm-config.h>
#include <llvm/Support/raw_ostream.h>
#include <sqlite3.h>
#include <string_view>

namespace graphc {
Value cacheCommand(int argc, char **argv);
Value snapshotCommand(int argc, char **argv);
Value oneShot(int argc, char **argv);
int serveCLI(int argc, char **argv);
} // namespace graphc
namespace {
using namespace graphc;

Object demo(int argc, char **argv) {
  CacheMode mode = CacheMode::Persistent;
  std::string objectPath;
  for (int i = 3; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--no-cache")
      mode = CacheMode::Disabled;
    else if (flag == "--object" && i + 1 < argc)
      objectPath = argv[++i];
    else
      throw Error("usage", "graphc demo DB [--no-cache] [--object FILE]");
  }
  Store store(argv[2]);
  auto id = NodeID::named("graphc.demo.double-positive");
  auto snapshot = store.head();
  if (!snapshot.find(id)) {
    if (!snapshot.nodes().empty())
      throw Error("demo", "use an empty store for the demo");
    auto tx = store.begin();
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
  const auto &stats = engine.stats("compile");
  Object result{{"node", id.str()},
                {"snapshot", snapshot.digest().hex()},
                {"target", target.triple},
                {"result", value.integer()},
                {"compilation_executions", stats.executions},
                {"compilation_reused", stats.reused},
                {"cache_validations", stats.validations},
                {"jit_links", 1}};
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
  Engine engine(store, read.view.select(store), options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report =
      verify(engine, options.policy, options.jobs).value(engine, read.verbose).object();
  report["commit"] = engine.view().id();
  return report;
}

Value command(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "version")
    return Object{{"graphc", GRAPHC_VERSION},
                  {"llvm", LLVM_VERSION_STRING},
                  {"sqlite", sqlite3_libversion()},
                  {"protocol", 1}};
  if (argc >= 3 && std::string_view(argv[1]) == "build")
    return buildCommand(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "snapshot")
    return snapshotCommand(argc, argv);
  if (argc >= 3 && std::string_view(argv[1]) == "cache")
    return cacheCommand(argc, argv);
  if (argc >= 3 && std::string_view(argv[1]) == "demo")
    return demo(argc, argv);
  if (argc >= 3 && std::string_view(argv[1]) == "verify")
    return verifyStore(argc, argv);
  if (argc == 2 && std::string_view(argv[1]) == "tools")
    return Object{{"tools", Session::tools()}};
  if (argc == 3 && std::string_view(argv[1]) == "tools") {
    for (auto &tool : Session::tools())
      if (tool.at("name").string() == argv[2])
        return std::move(tool);
    throw Error("operation", "unknown graph operation");
  }
  if (argc >= 3 &&
      (std::string_view(argv[1]) == "call" || std::string_view(argv[1]) == "apply"))
    return oneShot(argc, argv);
  throw Error(
      "usage",
      "graphc version | tools | demo DB | build DB | verify DB | session DB | call DB "
      "METHOD | apply DB | snapshot | cache");
}
} // namespace

int main(int argc, char **argv) {
  try {
    if (argc >= 3 && std::string_view(argv[1]) == "session")
      return graphc::serveCLI(argc, argv);
    auto result = command(argc, argv);
    llvm::outs() << graphc::json(result) << '\n';
    return result.find("ok") && !result.at("ok").boolean() ? 2 : 0;
  } catch (const graphc::Error &error) {
    llvm::errs() << graphc::json(graphc::diagnostic(error)) << '\n';
  } catch (const std::exception &error) {
    llvm::errs() << graphc::json(
                        graphc::Object{{"error", "internal"}, {"message", error.what()}})
                 << '\n';
  }
  return 1;
}
