#include "graphc/Verification/Certificate.h"
#include "Build.h"
#include "Selection.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Package.h"
#include "graphc/Verification/Verification.h"

namespace graphc {
Value certificateCommand(int argc, char **argv) {
  if (argc < 5)
    throw Error("usage", "graphc certificate DB CONTRACT NEW_FILE [view] [--no-cache] "
                         "[--solver-ms N] [--solver-rlimit N]");
  auto contract = NodeID::parse(argv[3]);
  auto destination = std::filesystem::path(pathArgument(argv[4]));
  Selection view;
  std::vector<char *> common{argv[0]};
  for (int i = 5; i < argc; ++i) {
    if (view.consume(i, argc, argv))
      continue;
    std::string_view flag(argv[i]);
    if (flag == "--no-cache" || flag == "--solver-ms" || flag == "--solver-rlimit")
      collectOption(common, i, argc, argv);
    else
      throw Error("usage", "unknown certificate option");
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1);
  Store store(argv[2]);
  Engine engine(store, view.select(store), options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  (void)packages::installed(engine.view());
  auto derived = decode(engine.run("derive_certificate", contract).bytes);
  if (!derived.find("certificate"))
    throw Error("certificate",
                derived.at("status").string() + ": " + derived.at("reason").string());
  auto &document = derived.at("certificate");
  auto expected = certificate::pin(decode(engine.run("portable_theorem", contract).bytes));
  auto summary = certificate::check(document, expected);
  auto bytes = json(document) + "\n";
  writeExclusive(destination, bytes);
  summary["bytes"] = bytes.size();
  summary["stats"] = statistics(engine, true);
  return summary;
}
} // namespace graphc
