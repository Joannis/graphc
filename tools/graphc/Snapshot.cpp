#include "../Options.h"
#include "graphc/Graph/Archive.h"

namespace graphc {
namespace {
constexpr auto Usage =
    "graphc snapshot export DB FILE [--branch NAME | --snapshot N] or "
    "graphc snapshot import DB FILE [--expect DIGEST] [--branch NAME] [--policy POLICY]";

Value exportSnapshot(int argc, char **argv) {
  if ((argc != 5 && argc != 7) || !std::filesystem::is_regular_file(argv[3]))
    throw Error("usage", Usage);
  Store store(argv[3]);
  auto select = [&] {
    if (argc == 5)
      return store.head();
    std::string_view flag(argv[5]), value(argv[6]);
    if (flag == "--branch")
      return store.head(value);
    if (flag == "--snapshot") {
      SnapshotID number{};
      auto end = value.data() + value.size();
      auto parsed = std::from_chars(value.data(), end, number);
      if (parsed.ec == std::errc{} && parsed.ptr == end && number > 0)
        return store.snapshot(number);
    }
    throw Error("usage", Usage);
  };
  auto snapshot = select();
  auto digest = writeArchive(snapshot, argv[4]);
  return Object{{"archive", digest.hex()},
                {"snapshot", snapshot.digest().hex()},
                {"commit", snapshot.id()},
                {"nodes", snapshot.nodes().size()}};
}

Value importSnapshot(int argc, char **argv) {
  std::optional<Digest> pin;
  std::optional<std::string> branch;
  std::vector<char *> common{argv[0]};
  for (int i = 5; i < argc; ++i) {
    auto flag = std::string_view(argv[i]);
    if (flag == "--expect" && i + 1 < argc && !pin)
      pin = Digest::parse(argv[++i]);
    else if (flag == "--branch" && i + 1 < argc && !branch)
      branch = argv[++i];
    else
      common.push_back(argv[i]);
  }
  bool verbose = false;
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, &verbose);
  if (!std::filesystem::is_regular_file(argv[4]))
    throw Error("archive", "expected a regular snapshot file");
  Store store(argv[3]);
  auto archive = readArchive(store, argv[4], pin, branch.value_or("main"));
  auto snapshot = archive.draft.preview();
  authorize(archive.draft.base(), snapshot, Access::Implementation);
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
  if (argc >= 5 && std::string_view(argv[2]) == "export")
    return exportSnapshot(argc, argv);
  if (argc >= 5 && std::string_view(argv[2]) == "import")
    return importSnapshot(argc, argv);
  throw Error("usage", Usage);
}
} // namespace graphc
