#include "graphc/Runtime/Runner.h"
#include <llvm/Config/llvm-config.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>
#include <sqlite3.h>
#include <string_view>

namespace {
using namespace graphc;
namespace json = llvm::json;

json::Object demo(int argc, char **argv) {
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
    snapshot = tx.commit();
  }
  auto target = Target::native();
  Engine engine(store, snapshot, mode);
  registerCompiler(engine, target);
  std::string object;
  auto value = Runner::sibling(argv[0]).execute(engine, id, Array{21}, &object);
  const auto &stats = engine.stats("compile");
  json::Object result{{"node", id.str()},
                      {"snapshot", snapshot.digest().hex()},
                      {"target", target.triple},
                      {"result", value.integer()},
                      {"compilation_executions", stats.executions},
                      {"compilation_reused", stats.reused},
                      {"cache_validations", stats.validations},
                      {"jit_links", 1}};
  if (!objectPath.empty()) {
    std::error_code ec;
    llvm::raw_fd_ostream out(objectPath, ec, llvm::sys::fs::CD_CreateNew);
    if (ec)
      throw Error("file", "cannot create object: " + ec.message());
    out.write(object.data(), object.size());
    out.close();
    if (out.has_error()) {
      out.clear_error();
      throw Error("file", "cannot write object");
    }
    result["object"] = hash("blob", object).hex();
  }
  return result;
}

json::Object command(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "version")
    return json::Object{{"graphc", GRAPHC_VERSION},
                        {"llvm", LLVM_VERSION_STRING},
                        {"sqlite", sqlite3_libversion()},
                        {"protocol", 1}};
  if (argc >= 3 && std::string_view(argv[1]) == "demo")
    return demo(argc, argv);
  throw Error("usage", "graphc version | graphc demo DB [--no-cache] [--object FILE]");
}
} // namespace

int main(int argc, char **argv) {
  try {
    llvm::outs() << llvm::json::Value(command(argc, argv)) << '\n';
    return 0;
  } catch (const graphc::Error &error) {
    llvm::errs() << llvm::json::Value(llvm::json::Object{{"error", error.code},
                                                         {"message", error.what()},
                                                         {"node", error.node}})
                 << '\n';
  } catch (const std::exception &error) {
    llvm::errs() << llvm::json::Value(
                        llvm::json::Object{{"error", "internal"}, {"message", error.what()}})
                 << '\n';
  }
  return 1;
}
