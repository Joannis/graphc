#pragma once
#include "graphc/API/Session.h"
#include <charconv>

namespace graphc {
inline bool helpFlag(std::string_view flag) { return flag == "-h" || flag == "--help"; }

inline const char *pathArgument(const char *arg) {
  if (!*arg || *arg == '-')
    throw Error("usage", "expected a path, prefix a name starting with '-' with ./");
  return arg;
}

inline Array launchFlags(bool authoring) {
  return {"--policy default|tested|critical|release",
          "--jobs 1..16",
          "--timeout-ms 1..60000",
          "--solver-ms 1..60000",
          "-O2",
          "--no-cache",
          authoring ? "--allow-spec-changes" : "--verbose"};
}

inline bool numericOption(std::string_view flag) {
  return flag == "--timeout-ms" || flag == "--solver-ms" || flag == "--jobs";
}

// Keep option/value pairs together while extracting command-specific flags.
// For example, --policy --branch main default is a malformed policy argument.
inline void collectOption(std::vector<char *> &common, int &index, int argc, char **argv) {
  std::string_view flag(argv[index]);
  common.push_back(argv[index]);
  if ((flag == "--policy" || numericOption(flag)) && index + 1 < argc)
    common.push_back(argv[++index]);
}

inline SessionOptions launchOptions(int argc, char **argv, int first, bool *verbose = nullptr,
                                    bool *structuredOnly = nullptr) {
  SessionOptions options{Runner::sibling(argv[0])};
  bool selectedPolicy = false;
  for (int i = first; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--verbose" && verbose)
      *verbose = true;
    else if (flag == "--structured-only" && structuredOnly)
      *structuredOnly = true;
    else if (flag == "--allow-spec-changes" && !verbose)
      options.access = Access::Specification;
    else if (flag == "--no-cache")
      options.cache = CacheMode::Disabled;
    else if (flag == "--policy" && i + 1 < argc) {
      if (std::exchange(selectedPolicy, true))
        throw Error("usage", "select only one policy");
      options.policy = policy(argv[++i]);
    } else if (flag == "-O2")
      options.target = Target::native(2);
    else if (numericOption(flag) && i + 1 < argc) {
      std::string_view number(argv[++i]);
      unsigned value = 0;
      auto end = number.data() + number.size();
      auto result = std::from_chars(number.data(), end, value);
      auto limit = flag == "--jobs" ? Engine::MaxJobs : 60000u;
      if (result.ec != std::errc{} || result.ptr != end || !value || value > limit)
        throw Error("options", std::string(flag) + " must be 1.." + std::to_string(limit));
      if (flag == "--jobs")
        options.jobs = value;
      else if (flag == "--timeout-ms")
        options.runner.timeout = std::chrono::milliseconds{value};
      else
        options.solver.timeoutMs = value;
    } else
      throw Error("usage", "unknown or incomplete option: " + std::string(flag));
  }
  return options;
}
} // namespace graphc
