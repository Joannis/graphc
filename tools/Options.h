#pragma once
#include "graphc/API/JSON.h"
#include "graphc/API/Session.h"
#include "graphc/Packages/Sources.h"
#include <charconv>
#include <filesystem>
#include <fstream>

namespace graphc {
inline bool helpFlag(std::string_view flag) { return flag == "-h" || flag == "--help"; }

inline const char *pathArgument(const char *arg) {
  if (!*arg || *arg == '-')
    throw Error("usage", "expected a path, prefix a name starting with '-' with ./");
  return arg;
}

inline Array launchFlags(bool authoring) {
  return {"--policy default|tested|critical|release",
          "--policy-file FILE",
          "--jobs 1..16",
          "--timeout-ms 1..60000",
          "--memory-bytes 0..134217728",
          "--solver-ms 1..60000",
          "--solver-rlimit 1..100000000",
          "-O2",
          "-O3",
          "-Ohost",
          "--local-byte-buffers (preview, requires -O3 or -Ohost)",
          "--no-cache",
          "--no-mutation-testing",
          authoring ? "--allow-spec-changes" : "--verbose"};
}

inline Value optionDocument(const char *file, std::string kind) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(pathArgument(file), ec))
    throw Error(kind, "expected a regular " + kind + " file");
  std::ifstream input(file, std::ios::binary);
  if (!input)
    throw Error(kind, "cannot open " + kind + " file");
  std::string bytes(1024 * 1024 + 1, '\0');
  input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  if (input.bad() || !input.eof())
    throw Error(kind, "failed to read " + kind + " file or exceeded 1 MiB");
  bytes.resize(static_cast<size_t>(input.gcount()));
  return parseJSON(bytes);
}

inline EvidencePolicy readPolicy(const char *file) {
  return EvidencePolicy::parse(optionDocument(file, "policy"));
}

inline bool numericOption(std::string_view flag) {
  return flag == "--timeout-ms" || flag == "--solver-ms" || flag == "--solver-rlimit" ||
         flag == "--jobs" || flag == "--memory-bytes";
}

// Keep option/value pairs together while extracting command-specific flags.
// For example, --policy --branch main default is a malformed policy argument.
inline void collectOption(std::vector<char *> &common, int &index, int argc, char **argv) {
  std::string_view flag(argv[index]);
  common.push_back(argv[index]);
  if ((flag == "--policy" || flag == "--policy-file" || flag == "--capabilities" ||
       flag == "--packages" || flag == "--live-store" || numericOption(flag)) &&
      index + 1 < argc)
    common.push_back(argv[++index]);
}

struct ProjectOptions {
  std::filesystem::path database, project, packages;
};

struct MCPOptions : ProjectOptions {
  bool structuredOnly = false, showProject = false, discardOnEOF = false;
  std::filesystem::path applicationLinks, adapterPolicy;
};

inline SessionOptions launchOptions(int argc, char **argv, int first, bool *verbose = nullptr,
                                    MCPOptions *mcp = nullptr, bool allowGrants = false,
                                    bool allowPackages = false, bool allowLive = false) {
  SessionOptions options{Runner::sibling(argv[0])};
  bool selectedPolicy = false, localByteBuffers = false;
  for (int i = first; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--verbose" && verbose)
      *verbose = true;
    else if (flag == "--live-store" && (mcp || allowLive) && options.liveStore.empty() &&
             i + 1 < argc)
      options.liveStore = pathArgument(argv[++i]);
    else if (flag == "--experiments" && mcp && options.experimentStore.empty() &&
             i + 1 < argc) {
      options.experimentStore = pathArgument(argv[++i]);
      if (!options.experimentStore.is_absolute())
        throw Error("usage", "--experiments requires an absolute journal path");
    } else if (flag == "--structured-only" && mcp)
      mcp->structuredOnly = true;
    else if (flag == "--discard-on-eof" && mcp)
      mcp->discardOnEOF = true;
    else if (flag == "--proof-gated-edits" && mcp)
      options.proofGatedEdits = true;
    else if (flag == "--db" && mcp && mcp->database.empty() && i + 1 < argc)
      mcp->database = pathArgument(argv[++i]);
    else if (flag == "--project" && mcp && mcp->project.empty() && i + 1 < argc)
      mcp->project = pathArgument(argv[++i]);
    else if (flag == "--show-project" && mcp)
      mcp->showProject = true;
    else if (flag == "--app-adapter-policy" && mcp && mcp->adapterPolicy.empty() &&
             i + 1 < argc)
      mcp->adapterPolicy = pathArgument(argv[++i]);
    else if (flag == "--app-native" && mcp && mcp->applicationLinks.empty() && i + 1 < argc)
      mcp->applicationLinks = pathArgument(argv[++i]);
    else if (flag == "--tools" && mcp && options.tools.all() && i + 1 < argc)
      options.tools = ToolSelection(argv[++i]);
    else if (flag == "--allow-spec-changes" && !verbose)
      options.access = Access::Specification;
    else if (flag == "--packages" && (mcp || allowPackages) && !options.sources &&
             i + 1 < argc) {
      auto file = pathArgument(argv[++i]);
      if (mcp)
        mcp->packages = file;
      options.sources = std::make_shared<packages::Sources>(packages::Sources::open(
          optionDocument(file, "package_source"), std::filesystem::path(file).parent_path()));
    } else if (flag == "--capabilities" && (allowGrants || mcp) && !options.grants &&
               i + 1 < argc)
      options.grants = CapabilityGrants::parse(optionDocument(argv[++i], "grant"));
    else if (flag == "--no-cache")
      options.cache = CacheMode::Disabled;
    else if (flag == "--no-mutation-testing")
      options.mutationTesting = false;
    else if ((flag == "--policy" || flag == "--policy-file") && i + 1 < argc) {
      if (std::exchange(selectedPolicy, true))
        throw Error("usage", "select only one policy");
      auto argument = argv[++i];
      options.policy =
          flag == "--policy-file" ? readPolicy(argument) : EvidencePolicy(policy(argument));
    } else if (flag == "-O2")
      options.target = Target::native(2);
    else if (flag == "-O3" || flag == "-Ohost")
      options.target = Target::native(flag == "-O3" ? 3 : 4);
    else if (flag == "--local-byte-buffers")
      localByteBuffers = true;
    else if (numericOption(flag) && i + 1 < argc) {
      std::string_view number(argv[++i]);
      unsigned value = 0;
      auto end = number.data() + number.size();
      auto result = std::from_chars(number.data(), end, value);
      auto limit = flag == "--jobs"            ? Engine::MaxJobs
                   : flag == "--memory-bytes"  ? MaxMemoryBytes
                   : flag == "--solver-rlimit" ? 100'000'000u
                                               : 60000u;
      unsigned minimum = flag == "--memory-bytes" ? 0u : 1u;
      if (result.ec != std::errc{} || result.ptr != end || value < minimum || value > limit)
        throw Error("options", std::string(flag) + " must be " + std::to_string(minimum) +
                                   ".." + std::to_string(limit));
      if (flag == "--jobs")
        options.jobs = value;
      else if (flag == "--timeout-ms")
        options.runner.timeout = std::chrono::milliseconds{value};
      else if (flag == "--memory-bytes")
        options.runner.memoryBytes = value;
      else if (flag == "--solver-rlimit")
        options.solver.resourceLimit = value;
      else
        options.solver.timeoutMs = value;
    } else
      throw Error("usage", "unknown or incomplete option: " + std::string(flag));
  }
  if (localByteBuffers) {
    auto optimization = options.target.optimization;
    if (optimization != 3 && optimization != 4)
      throw Error("options", "--local-byte-buffers requires -O3 or -Ohost");
    options.target = Target::native(optimization == 3 ? 5 : 6);
  }
  if (!options.liveStore.empty() && !options.experimentStore.empty()) {
    namespace fs = std::filesystem;
    std::error_code error;
    if (fs::weakly_canonical(options.liveStore) ==
            fs::weakly_canonical(options.experimentStore) ||
        fs::equivalent(options.liveStore, options.experimentStore, error))
      throw Error("usage", "live state and experiments require separate journals");
  }
  return options;
}
} // namespace graphc
