#include "Selection.h"
#include "graphc/Graph/Archive.h"

namespace graphc {
namespace {
constexpr auto Usage = "graphc snapshot export DB FILE [--branch NAME | --snapshot N] or "
                       "graphc snapshot import DB FILE [--expect DIGEST] [--branch NAME] "
                       "[--policy POLICY] [--allow-spec-changes]";

Value exportSnapshot(int argc, char **argv) {
  if (!std::filesystem::is_regular_file(argv[3]))
    throw Error("usage", Usage);
  Selection view;
  if (argc > 5) {
    int index = 5;
    if (!view.consume(index, argc, argv) || index + 1 != argc)
      throw Error("usage", Usage);
  }
  Store store(argv[3]);
  auto snapshot = view.select(store);
  auto digest = writeArchive(snapshot, argv[4]);
  return Object{{"archive", digest.hex()},
                {"snapshot", snapshot.digest().hex()},
                {"commit", snapshot.id()},
                {"nodes", snapshot.nodes().size()}};
}

Value importSnapshot(int argc, char **argv) {
  std::optional<Digest> pin;
  Selection destination;
  Access access = Access::Implementation;
  std::vector<char *> common{argv[0]};
  for (int i = 5; i < argc; ++i) {
    auto flag = std::string_view(argv[i]);
    if (flag == "--expect" && i + 1 < argc && !pin)
      pin = Digest::parse(argv[++i]);
    else if (flag == "--allow-spec-changes" && access == Access::Implementation)
      access = Access::Specification;
    else if (destination.consume(i, argc, argv)) {
      if (destination.number)
        throw Error("usage", "snapshot import requires a destination branch");
    } else
      collectOption(common, i, argc, argv);
  }
  bool verbose = false;
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, &verbose);
  if (!std::filesystem::is_regular_file(argv[4]))
    throw Error("archive", "expected a regular snapshot file");
  Store store(argv[3]);
  auto archive = readArchive(store, argv[4], pin, destination.branch.value_or("main"));
  auto snapshot = archive.draft.preview();
  authorize(archive.draft.base(), snapshot, access);
  Engine engine(store, snapshot, options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report = verify(engine, options.policy, options.jobs);
  auto output = report.value(engine, verbose).object();
  output["archive"] = archive.digest.hex();
  output["nodes"] = snapshot.nodes().size();
  if (report.ok())
    output["committed"] = archive.draft.commit().id();
  return output;
}
} // namespace

Value snapshotCommand(int argc, char **argv) {
  if (argc >= 5) {
    pathArgument(argv[3]);
    pathArgument(argv[4]);
  }
  if (argc >= 5 && std::string_view(argv[2]) == "export")
    return exportSnapshot(argc, argv);
  if (argc >= 5 && std::string_view(argv[2]) == "import")
    return importSnapshot(argc, argv);
  throw Error("usage", Usage);
}
} // namespace graphc
