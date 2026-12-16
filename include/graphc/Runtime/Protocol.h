#pragma once
#include <cstddef>
#include <string_view>

namespace graphc::protocol {
inline constexpr int Version = 7;
inline constexpr std::string_view ReplyMagic = "GCR\x07";
inline constexpr size_t MaxCases = 256;
inline constexpr size_t MaxInput = 64 * 1024 * 1024;
inline constexpr size_t MaxHeader = 1024 * 1024;
inline constexpr size_t MaxResponse = 256 * 1024;
inline constexpr unsigned char BatchOutputLimit = 255;
inline constexpr size_t MaxUnits = 65536;
} // namespace graphc::protocol
