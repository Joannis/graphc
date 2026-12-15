#pragma once
#include <cstddef>

namespace graphc::protocol {
inline constexpr int Version = 1;
inline constexpr size_t MaxInput = 64 * 1024 * 1024;
inline constexpr size_t MaxHeader = 1024 * 1024;
inline constexpr size_t MaxResponse = 4096;
inline constexpr size_t MaxUnits = 65536;
} // namespace graphc::protocol
