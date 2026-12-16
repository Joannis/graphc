#pragma once
#include "graphc/API/Session.h"
#include <charconv>

namespace graphc {
inline SessionOptions launchOptions(int argc, char **argv, int first) {
  SessionOptions options{Runner::sibling(argv[0])};
  for (int i = first; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--allow-spec-changes")
      options.access = Access::Specification;
    else if (flag == "--no-cache")
      options.cache = CacheMode::Disabled;
    else if (flag == "--policy" && i + 1 < argc)
      options.policy = policy(argv[++i]);
    else if (flag == "-O2")
      options.target = Target::native(2);
    else if ((flag == "--timeout-ms" || flag == "--solver-ms") && i + 1 < argc) {
      std::string_view number(argv[++i]);
      unsigned ms;
      auto end = number.data() + number.size();
      auto result = std::from_chars(number.data(), end, ms);
      if (result.ec != std::errc{} || result.ptr != end || !ms || ms > 60000)
        throw Error("options", "timeout must be 1..60000 ms");
      if (flag == "--timeout-ms")
        options.runner.timeout = std::chrono::milliseconds{ms};
      else
        options.solver.timeoutMs = ms;
    } else
      throw Error("usage", "unknown or incomplete option: " + std::string(flag));
  }
  return options;
}
} // namespace graphc
