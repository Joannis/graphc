#pragma once
#include <cstddef>
#include <string_view>

namespace graphc::protocol {
inline constexpr int Version = 13;
inline constexpr std::string_view ReplyMagic = "GCR\x0d";
inline constexpr std::string_view CallMagic = "GCX\x0d";
inline constexpr std::string_view ResultMagic = "GCY\x0d";
inline constexpr std::string_view StreamMagic = "GCS\x0d";
inline constexpr std::string_view PageMagic = "GCP\x0d";
// Optional profiling dialogue. No change to ordinary v13 requests or replies.
inline constexpr std::string_view ProfileMagic = "GCT\x01";
// Opt-in tensor grids have a 16-bit row index and exactly one scalar result.
inline constexpr std::string_view GridMagic = "GCG\x01";
// Native verification-only link receipt and template control dialogue.
inline constexpr std::string_view TestLinkMagic = "GCL\x01";
inline constexpr std::string_view TestRunMagic = "GCA\x01";
inline constexpr char TemplateActivation = 'A', TemplateComplete = 'C';
inline constexpr std::string_view MetalGrid = "graphc.metal-grid/1";
inline constexpr size_t MaxGrid = 8192;
inline constexpr size_t ProfileSamples = 7;
inline constexpr size_t ProfileMaxCalls = 1024 * 1024; // per sample
enum StreamPhase : unsigned char { Pull = 0, Drain, Complete };
inline constexpr size_t StreamHeader = 17; // phase, page number, output size
inline constexpr size_t MaxStreamPages = 65536;
inline constexpr size_t MaxStreamBytes = 1024 * 1024 * 1024;
// Byte offsets after CallMagic and the implementation stamp.
inline constexpr size_t CallCase = 0;
inline constexpr size_t CallNode = CallCase + 1;
inline constexpr size_t CallSite = CallNode + 16;
inline constexpr size_t CallKey = CallSite + 2;
inline constexpr size_t CallInputs = CallKey + 32;
inline constexpr size_t CallOutputs = CallInputs + 1;
inline constexpr size_t CallPayload = CallOutputs + 1; // big-endian byte count
inline constexpr size_t CallHeader = CallPayload + 4;
inline constexpr size_t MaxCalls = 256;
inline constexpr size_t MaxCases = 256;
inline constexpr size_t MaxTaskLaunches = 256;
inline constexpr size_t MaxInput = 64 * 1024 * 1024;
inline constexpr size_t MaxHeader = 1024 * 1024;
inline constexpr size_t MaxResponse = 256 * 1024;
inline constexpr unsigned char BatchOutputLimit = 255;
inline constexpr unsigned char BatchCollectionLimit = 254;
inline constexpr size_t MaxUnits = 65536;
} // namespace graphc::protocol
