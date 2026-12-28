#pragma once

#include "../Options.h"
#include "graphc/Bindings/Bindings.h"
#include "graphc/Verification/Component.h"

namespace graphc {
// A committed view is pinned once per command, before any policy or cache work.
struct Selection {
  std::optional<SnapshotID> number;
  std::optional<std::string> branch;

  bool consume(int &index, int argc, char **argv) {
    std::string_view flag(argv[index]);
    constexpr std::string_view prefix = "--branch=";
    bool attached = flag.starts_with(prefix);
    if (!attached && flag != "--branch" && flag != "--snapshot")
      return false;
    if (number || branch || (!attached && index + 1 == argc))
      throw Error("usage", "select one committed view with --branch NAME or --snapshot N");
    std::string_view value = attached ? flag.substr(prefix.size()) : argv[++index];
    if (flag != "--snapshot") {
      if (value.empty() || (!attached && value.starts_with('-')))
        throw Error("usage", "expected a branch name, use --branch=NAME for a leading '-'");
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

struct ExportSelection : Selection {
  std::optional<NodeID> module;

  bool consume(int &index, int argc, char **argv) {
    if (std::string_view(argv[index]) != "--module")
      return Selection::consume(index, argc, argv);
    if (module || index + 1 == argc || argv[index + 1][0] == '-')
      throw Error("usage", "expected one --module UUID");
    module = NodeID::parse(argv[++index]);
    return true;
  }
  Snapshot project(const Snapshot &source) const {
    return module ? moduleSnapshot(source, *module) : source;
  }
  void describe(Object &output, const Snapshot &source) const {
    output["commit"] = source.id();
    if (module) {
      output["source_snapshot"] = source.digest().hex();
      output["module"] = module->str();
    }
  }
};

struct BuildSelection {
  bool service = false;
  bool standardInput = false;
  bool streaming = false;
  bool lines = false;
  std::optional<size_t> chunkBytes;
  bool standardOutput = false;
  bool library = false;
  std::vector<std::string> bindings;
  bool wasm = false;
  bool webgpu = false;
  const char *shapes = nullptr, *device = nullptr, *plan = nullptr;
  const char *native = nullptr;
  const char *probe = nullptr;
  const char *adapterPolicy = nullptr;
  const char *replay = nullptr;
  const char *record = nullptr;
  std::optional<NodeID> root;
  std::optional<Digest> expectedInterface;
  std::optional<std::string_view> entry;
  std::optional<std::filesystem::path> output;
  std::optional<std::filesystem::path> executable;
};

struct ReadOptions {
  ExportSelection view;
  bool requirePolicy = false;
  bool verbose = false;

  SessionOptions parse(int argc, char **argv, int first, BuildSelection *build = nullptr) {
    std::vector<char *> common{argv[0]};
    std::optional<std::string_view> triple;
    for (int i = first; i < argc; ++i) {
      std::string_view flag(argv[i]);
      if (view.consume(i, argc, argv))
        continue;
      if (flag == "--target") {
        if (triple || i + 1 == argc || !*argv[i + 1] || *argv[i + 1] == '-')
          throw Error("usage", "expected one --target TRIPLE");
        triple = argv[++i];
      } else if (build && flag == "--shapes" && !build->shapes && i + 1 < argc)
        build->shapes = argv[++i];
      else if (build && flag == "--device" && !build->device && i + 1 < argc)
        build->device = argv[++i];
      else if (build && flag == "--if-plan" && !build->plan && i + 1 < argc)
        build->plan = argv[++i];
      else if (build && flag == "--service" && !build->service)
        build->service = true;
      else if (build && flag == "--probe" && i + 1 < argc && !build->probe)
        build->probe = pathArgument(argv[++i]);
      else if (build && flag == "--adapter-policy" && i + 1 < argc && !build->adapterPolicy)
        build->adapterPolicy = pathArgument(argv[++i]);
      else if (build && flag == "--native" && i + 1 < argc && !build->native)
        build->native = pathArgument(argv[++i]);
      else if (build && flag == "--bind" && build->bindings.empty() && i + 1 < argc)
        build->bindings = bindings::languages(argv[++i]);
      else if (build && flag == "--stdin" && !build->standardInput)
        build->standardInput = true;
      else if (build && flag == "--stream" && !build->streaming)
        build->streaming = true;
      else if (build && flag == "--lines" && !build->lines)
        build->lines = true;
      else if (build && flag == "--chunk-bytes" && !build->chunkBytes && i + 1 < argc) {
        std::string_view value(argv[++i]);
        size_t bytes = 0;
        auto end = value.data() + value.size();
        auto parsed = std::from_chars(value.data(), end, bytes);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !bytes || bytes > MaxInputBytes)
          throw Error("usage", "--chunk-bytes requires 1..16777216");
        build->chunkBytes = bytes;
      } else if (build && flag == "--stdout" && !build->standardOutput)
        build->standardOutput = true;
      else if (build && flag == "--replay" && i + 1 < argc && !build->replay)
        build->replay = pathArgument(argv[++i]);
      else if (build && flag == "--record" && i + 1 < argc && !build->record)
        build->record = pathArgument(argv[++i]);
      else if (build && flag == "--expect-interface" && i + 1 < argc &&
               !build->expectedInterface)
        build->expectedInterface = Digest::parse(argv[++i]);
      else if (build && flag == "--root" && i + 1 < argc && !build->root)
        build->root = NodeID::parse(argv[++i]);
      else if (build && flag == "--entry" && i + 1 < argc && !build->entry && *argv[i + 1] &&
               *argv[i + 1] != '-')
        build->entry = argv[++i];
      else if (build && flag == "--exe" && i + 1 < argc && !build->executable)
        build->executable = pathArgument(argv[++i]);
      else if (build &&
               (flag == "--out" || flag == "--library" || flag == "--wasm" ||
                flag == "--webgpu") &&
               i + 1 < argc && !build->output) {
        build->library = flag == "--library";
        build->webgpu = flag == "--webgpu";
        build->wasm = flag == "--wasm" || build->webgpu;
        build->output = pathArgument(argv[++i]);
      } else {
        requirePolicy |= flag == "--policy" || flag == "--policy-file";
        collectOption(common, i, argc, argv);
      }
    }
    if (build && ((build->root && build->entry) || (build->output && build->executable)))
      throw Error("usage", "choose one entry and one output mode");
    auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, &verbose,
                                 nullptr, build && std::string_view(argv[1]) == "run");
    if (triple && build && build->wasm)
      throw Error("target", "browser outputs cannot select a CPU triple");
    if (triple)
      options.target = Target::forTriple(*triple, options.target.optimization);
    return options;
  }
};
} // namespace graphc
