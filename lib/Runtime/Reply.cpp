#include "Reply.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Semantics/Storage.h"
#include "graphc/Semantics/Tasks.h"
#include <algorithm>
#include <bit>

namespace graphc::protocol {
std::optional<Call> parseCall(std::string_view bytes, std::string_view implementation,
                              size_t count) {
  if (!count || count > MaxCases || !bytes.starts_with(CallMagic))
    throw Error("worker", "invalid worker call frame");
  bytes.remove_prefix(CallMagic.size());
  if (bytes.size() < implementation.size() + CallHeader)
    return std::nullopt;
  if (!bytes.starts_with(implementation))
    throw Error("worker", "execution worker implementation mismatch");
  bytes.remove_prefix(implementation.size());
  auto byte = [&](size_t i) { return static_cast<unsigned char>(bytes[i]); };
  Call call{};
  call.index = byte(CallCase);
  std::copy_n(bytes.begin() + CallNode, call.origin.bytes.size(), call.origin.bytes.begin());
  call.site = (byte(CallSite) << 8) | byte(CallSite + 1);
  std::copy_n(bytes.begin() + CallKey, call.key.bytes.size(), call.key.bytes.begin());
  size_t in = byte(CallInputs);
  call.width = byte(CallOutputs);
  size_t payload = 0;
  for (size_t i = 0; i < 4; ++i)
    payload = (payload << 8) | byte(CallPayload + i);
  if (call.index >= count || !call.site || call.site > MaxExpressionOperations ||
      in > MaxSlots || !call.width || call.width > MaxSlots || payload > MaxExternalBytes)
    throw Error("worker", "invalid worker call shape");
  bytes.remove_prefix(CallHeader);
  if (bytes.size() < in * 8 + payload)
    return std::nullopt;
  if (bytes.size() != in * 8 + payload)
    throw Error("worker", "trailing worker call bytes");
  for (size_t i = 0; i < in; ++i) {
    uint64_t bits = 0;
    for (size_t j = 0; j < 8; ++j)
      bits = (bits << 8) | byte(i * 8 + j);
    call.inputs.push_back(std::bit_cast<int64_t>(bits));
  }
  call.payload = bytes.substr(in * 8);
  return call;
}

std::string resultPacket(std::span<const int64_t> slots, std::string_view payload) {
  if (slots.empty() || slots.size() > MaxSlots || payload.size() > MaxExternalBytes ||
      (!payload.empty() && (slots.size() != 1 || uint64_t(slots.front()) != payload.size())))
    throw Error("worker", "invalid external result width");
  std::string data(ResultMagic);
  data.push_back(static_cast<char>(slots.size()));
  for (uint64_t bits : slots)
    for (int shift = 56; shift >= 0; shift -= 8)
      data.push_back(static_cast<char>(bits >> shift));
  data.append(payload);
  return data;
}

Array parseReply(std::string_view bytes, std::string_view implementation, size_t count,
                 size_t width, std::vector<std::string> *outputs, MemoryReply *memory,
                 TaskReply *tasks, bool grid) {
  const auto *collection = memory ? memory->collection : nullptr;
  if ((memory && (memory->budget > MaxMemoryBytes ||
                  (!memory->imported.empty() && memory->imported.size() != count))) ||
      (collection && (width != 1 || !collection->owner())))
    throw Error("worker", "invalid worker memory request");
  auto maximum =
      MaxResponse + (outputs ? MaxOutputBytes : 0) + (collection ? MaxCollectionBytes : 0);
  if ((grid && (memory || tasks || outputs || width != 1)) || !count ||
      count > (grid ? MaxGrid : MaxCases) || !width || width > MaxSlots ||
      bytes.size() > maximum)
    throw Error("worker", "invalid worker reply shape");
  if (tasks && (memory || outputs || !tasks->workers || tasks->workers > MaxWorkers ||
                tasks->jobs < 2 || tasks->jobs > MaxChannels + 1 ||
                tasks->jobs > MaxTaskLaunches / count || (tasks->fallible && width < 3)))
    throw Error("worker", "invalid task reply shape");
  // Only setup and orchestration failures use canonical diagnostics.
  // They cannot supply a result or guard failure.
  auto magic = grid ? GridMagic : ReplyMagic;
  if (!bytes.starts_with(magic)) {
    if (bytes.starts_with(ReplyMagic) || bytes.starts_with(GridMagic))
      throw Error("worker", "wrong reply mode");
    if (bytes.size() > MaxResponse)
      throw Error("worker", "oversized worker diagnostic");
    auto diagnostic = decode(bytes);
    if (diagnostic.at("worker").string() != implementation)
      throw Error("worker", "execution worker implementation mismatch");
    throw Error(diagnostic.at("error").string(), diagnostic.at("message").string(),
                diagnostic.at("node").string());
  }
  bytes.remove_prefix(magic.size());
  if (!bytes.starts_with(implementation) || bytes.size() == implementation.size())
    throw Error("worker", "execution worker implementation mismatch");
  bytes.remove_prefix(implementation.size());
  auto code = static_cast<unsigned char>(bytes.front());
  bytes.remove_prefix(1);
  if (code == BatchOutputLimit && outputs && count > 1 && bytes.empty())
    throw Error("limit", "combined output exceeds 16 MiB, use smaller batches");
  if (code == BatchCollectionLimit && collection && bytes.empty())
    throw Error("limit", "collection results exceed 16 MiB, serialize with the output effect "
                         "or use smaller batches");
  size_t index = 0;
  if (grid) {
    if (bytes.size() < 2)
      throw Error("worker", "truncated grid reply");
    index = size_t(static_cast<unsigned char>(bytes.front())) << 8;
    bytes.remove_prefix(1);
  }
  if (bytes.empty())
    throw Error("worker", "truncated row index");
  index |= static_cast<unsigned char>(bytes.front());
  if (code) {
    auto name = guardReason(code);
    NodeID id;
    if (name.empty() || (!outputs && name == "output_limit") ||
        (!outputs && !memory && name == "byte_range") ||
        (!memory && (name == "allocation" || name == "invalid_owner" ||
                     name == "missing_key" || name == "capability_limit")) ||
        bytes.size() != 3 + id.bytes.size() || index >= count)
      throw Error("worker", "invalid worker guard reply");
    std::copy_n(bytes.begin() + 1, id.bytes.size(), id.bytes.begin());
    size_t site =
        (static_cast<unsigned char>(bytes[17]) << 8) | static_cast<unsigned char>(bytes[18]);
    if (site > MaxExpressionOperations || (name == "depth" && site))
      throw Error("worker", "invalid worker guard site");
    std::string reason(name);
    throw GuardFailure(reason, reason + " guard failed", id.str(), index, site);
  }
  if (bytes.size() < 2 + count * (width + (outputs ? 1 : 0)) * 8 || index != count - 1 ||
      static_cast<unsigned char>(bytes[1]) != width)
    throw Error("worker", "unexpected worker result shape");
  bytes.remove_prefix(2);
  Array results;
  results.reserve(count);
  size_t available = MaxOutputBytes;
  size_t remaining = MaxCollectionBytes, values = MaxHostValues;
  std::vector<MemoryReport> reports;
  std::vector<std::string> captured;
  size_t started = 0, cancelled = 0, parallel = 0;
  auto word = [&]() {
    if (bytes.size() < 8)
      throw Error("worker", "truncated worker word");
    uint64_t bits = 0;
    for (unsigned char byte : bytes.substr(0, 8))
      bits = (bits << 8) | byte;
    bytes.remove_prefix(8);
    return bits;
  };
  for (size_t i = 0; i < count; ++i) {
    Array row;
    row.reserve(width);
    for (size_t j = 0; j < width; ++j)
      row.emplace_back(std::bit_cast<int64_t>(word()));
    if (tasks) {
      if (bytes.size() < 3)
        throw Error("worker", "truncated task receipt");
      auto launches = static_cast<unsigned char>(bytes[0]);
      auto peak = static_cast<unsigned char>(bytes[1]);
      auto stopped = static_cast<unsigned char>(bytes[2]);
      bytes.remove_prefix(3);
      if (!launches || launches > tasks->jobs || !peak || peak > tasks->workers ||
          peak > launches || peak >= tasks->jobs || stopped >= launches ||
          (stopped && peak == 1) ||
          (launches == tasks->jobs ? stopped != 0
                                   : !tasks->fallible || row[0].integer() != 0))
        throw Error("worker", "invalid task receipt");
      started += launches;
      cancelled += stopped;
      parallel += peak > 1;
    }
    if (memory) {
      auto peak = word(), allocations = word();
      if (peak > memory->budget || allocations > INT64_MAX ||
          (!memory->imported.empty() && (peak < memory->imported[i].bytes ||
                                         allocations < memory->imported[i].allocations)) ||
          ((peak != 0) != (allocations != 0)) || (peak && peak < GC_DESCRIPTOR_BYTES))
        throw Error("worker", "invalid allocation accounting");
      reports.push_back({memory->budget, peak, allocations});
    }
    if (collection) {
      auto length = word();
      if (row[0].integer() || length > remaining || length > bytes.size())
        throw Error("worker", "invalid worker collection result");
      try {
        CollectionUsage charged;
        results.push_back(
            collection->decodeCollection(bytes.substr(0, length), &values, &charged));
        if (reports.back().peak < charged.bytes ||
            reports.back().allocations < charged.allocations)
          throw Error("worker", "invalid worker collection result");
      } catch (const Error &e) {
        throw Error(e.code == "limit" ? "limit" : "worker", e.what());
      }
      bytes.remove_prefix(length);
      remaining -= length;
    } else {
      results.emplace_back(std::move(row));
    }
    if (outputs) {
      auto length = word();
      if (length > bytes.size() || length > available)
        throw Error("worker", "invalid worker output length");
      available -= length;
      captured.emplace_back(bytes.substr(0, length));
      bytes.remove_prefix(length);
    }
  }
  if (!bytes.empty())
    throw Error("worker", "trailing worker bytes");
  if (tasks) {
    tasks->started = started;
    tasks->cancelled = cancelled;
    tasks->parallel = parallel;
  }
  if (outputs)
    *outputs = std::move(captured);
  if (memory)
    memory->reports = std::move(reports);
  return results;
}
} // namespace graphc::protocol
