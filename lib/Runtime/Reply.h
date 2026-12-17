#pragma once
#include "graphc/Runtime/Runner.h"

namespace graphc::protocol {
struct Call {
  NodeID origin;
  size_t site, index;
  Digest key;
  std::vector<int64_t> inputs;
  size_t width;
};
// Returns no value only for a prefix of one external-call frame.
std::optional<Call> parseCall(std::string_view bytes, std::string_view implementation,
                              size_t count);
std::string resultPacket(std::span<const int64_t> slots);

// Parse only a bounded, completed child response. The expected shape and
// implementation come from the parent, never from the returned bytes.
Array parseReply(std::string_view bytes, std::string_view implementation, size_t count,
                 size_t width, std::vector<std::string> *outputs = nullptr);
} // namespace graphc::protocol
