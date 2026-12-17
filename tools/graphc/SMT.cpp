#include "graphc/Verification/SMT.h"
#include "Build.h"
#include "Selection.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Package.h"

namespace graphc {
Value smtCommand(int argc, char **argv) {
  if (argc < 4)
    throw Error("usage", "graphc smt DB NEW_DIR [--root UUID] [view] [--no-cache]");
  auto directory = std::filesystem::path(pathArgument(argv[3]));
  Selection view;
  std::optional<NodeID> root;
  auto mode = CacheMode::Persistent;
  for (int i = 4; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (view.consume(i, argc, argv))
      continue;
    if (flag == "--root" && i + 1 < argc && !root)
      root = NodeID::parse(argv[++i]);
    else if (flag == "--no-cache")
      mode = CacheMode::Disabled;
    else
      throw Error("usage", "unknown or incomplete SMT option");
  }
  Store store(argv[2]);
  Engine engine(store, view.select(store), mode);
  registerVerification(engine, Target::native(), Runner::sibling(argv[0]));
  const auto &snapshot = engine.view();
  (void)packages::installed(snapshot);
  auto plan = smtPlan(engine, root);
  Object header{{"format", 1},
                {"kind", "graphc-smt"},
                {"semantics", SemanticsVersion},
                {"snapshot", snapshot.digest().hex()},
                {"contracts", plan.obligations.size()},
                {"depth_bound", plan.depthBound}};
  if (root)
    header["root"] = root->str();
  std::error_code ec;
  if (!std::filesystem::create_directory(directory, ec))
    throw Error("file", ec ? ec.message() : "output directory already exists");
  std::string manifest = json(header) + "\n";
  for (const auto &item : plan.obligations) {
    auto entry = item.summary();
    auto write = [&](const std::string &key, std::string_view script) {
      auto file = item.contract.str() + "." + key + ".smt2";
      writeExclusive(directory / file, script);
      std::get<Object>(entry.at(key).data)["file"] = file;
    };
    write("domain", item.domain);
    write("violation", item.violation);
    manifest += json(entry) + "\n";
  }
  // The manifest is the completion marker. Partial exports cannot be reused.
  writeExclusive(directory / "manifest.jsonl", manifest);
  header["manifest"] = hash("smt-manifest", manifest).hex();
  header["commit"] = snapshot.id();
  header["stats"] = statistics(engine, true);
  return header;
}
} // namespace graphc
