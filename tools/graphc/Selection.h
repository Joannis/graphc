#pragma once

#include "../Options.h"

namespace graphc {
// A committed view is pinned once per command, before any policy or cache work.
struct Selection {
  std::optional<SnapshotID> number;
  std::optional<std::string> branch;

  bool consume(int &index, int argc, char **argv) {
    std::string_view flag(argv[index]);
    if (flag != "--branch" && flag != "--snapshot")
      return false;
    if (number || branch || index + 1 == argc)
      throw Error("usage", "select one committed view with --branch NAME or --snapshot N");
    std::string_view value(argv[++index]);
    if (flag == "--branch") {
      branch = value;
    } else {
      SnapshotID id{};
      auto end = value.data() + value.size();
      auto parsed = std::from_chars(value.data(), end, id);
      if (parsed.ec != std::errc{} || parsed.ptr != end || id < 1)
        throw Error("usage", "expected a positive snapshot number");
      number = id;
    }
    return true;
  }
  Snapshot select(const Store &store) const {
    return number ? store.snapshot(*number) : store.head(branch.value_or("main"));
  }
};

struct BuildSelection {
  std::optional<NodeID> root;
  std::optional<std::filesystem::path> output;
};

struct ReadOptions {
  Selection view;
  bool requirePolicy = false;
  bool verbose = false;

  SessionOptions parse(int argc, char **argv, int first, BuildSelection *build = nullptr) {
    std::vector<char *> common{argv[0]};
    for (int i = first; i < argc; ++i) {
      std::string_view flag(argv[i]);
      if (view.consume(i, argc, argv))
        continue;
      if (build && flag == "--root" && i + 1 < argc && !build->root)
        build->root = NodeID::parse(argv[++i]);
      else if (build && flag == "--out" && i + 1 < argc && !build->output)
        build->output = argv[++i];
      else {
        if (flag == "--policy" && std::exchange(requirePolicy, true))
          throw Error("usage", "select only one policy");
        common.push_back(argv[i]);
      }
    }
    return launchOptions(static_cast<int>(common.size()), common.data(), 1, &verbose);
  }
};
} // namespace graphc
