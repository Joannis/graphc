#pragma once
#include "graphc/Runtime/Runner.h"

namespace graphc::protocol {
struct Call {
  NodeID origin;
  size_t site, index;
  Digest key;
  std::vector<int64_t> inputs;
  size_t width;
  std::string payload;
};
// Returns no value only for a prefix of one external-call frame.
std::optional<Call> parseCall(std::string_view bytes, std::string_view implementation,
                              size_t count);
std::string resultPacket(std::span<const int64_t> slots, std::string_view payload = {});

struct MemoryReply {
  size_t budget = 0;
  const Type *collection = nullptr;
  std::vector<MemoryReport> reports;
  std::vector<CollectionUsage> imported{};
};

struct TaskReply {
  size_t jobs = 0, workers = 0;
  bool fallible = false;
  size_t started = 0, cancelled = 0, parallel = 0;
};

// Parse only a bounded, completed child response. The expected shape and
// implementation come from the parent, never from the returned bytes.
Array parseReply(std::string_view bytes, std::string_view implementation, size_t count,
                 size_t width, std::vector<std::string> *outputs = nullptr,
                 MemoryReply *memory = nullptr, TaskReply *tasks = nullptr,
                 bool grid = false);
} // namespace graphc::protocol
