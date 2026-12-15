#include <llvm/Config/llvm-config.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>
#include <sqlite3.h>
#include <string_view>

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "version") {
    llvm::outs() << llvm::json::Value(llvm::json::Object{{"graphc", GRAPHC_VERSION},
                                                         {"llvm", LLVM_VERSION_STRING},
                                                         {"sqlite", sqlite3_libversion()},
                                                         {"protocol", 1}})
                 << '\n';
    return 0;
  }
  llvm::errs() << R"({"error":"usage: graphc version"})" << '\n';
  return 2;
}
