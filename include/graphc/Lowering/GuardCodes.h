#pragma once

#include <cstdint>
#include <iterator>
#include <string_view>

namespace graphc {
// Indices are part of both the object ABI and the worker protocol. The
// standalone C failure handler in lib/Runtime/Guard.c mirrors this table.
inline constexpr std::string_view GuardReasons[]{
    "",        "division",   "assertion",     "depth",       "bounds",
    "variant", "byte_range", "output_limit",  "capacity",    "unicode",
    "numeric", "allocation", "invalid_owner", "missing_key", "capability_limit"};

constexpr std::string_view guardReason(int64_t code) {
  if (code < 1 || static_cast<uint64_t>(code) >= std::size(GuardReasons))
    return {};
  return GuardReasons[code];
}

constexpr int64_t guardCode(std::string_view reason) {
  for (size_t i = 1; i < std::size(GuardReasons); ++i)
    if (reason == GuardReasons[i])
      return static_cast<int64_t>(i);
  return 0;
}
} // namespace graphc
