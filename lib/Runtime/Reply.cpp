#include "Reply.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <bit>

namespace graphc::protocol {
Array parseReply(std::string_view bytes, std::string_view implementation, size_t count,
                 size_t width) {
  if (!count || count > MaxCases || !width || width > MaxSlots || bytes.size() > MaxResponse)
    throw Error("worker", "invalid worker reply shape");
  // Only setup failures use the canonical diagnostic encoding. In particular
  // a pre-filter packet can never supply an evaluated result or guard failure.
  if (!bytes.starts_with(ReplyMagic)) {
    auto diagnostic = decode(bytes);
    if (diagnostic.at("worker").string() != implementation)
      throw Error("worker", "execution worker implementation mismatch");
    throw Error(diagnostic.at("error").string(), diagnostic.at("message").string(),
                diagnostic.at("node").string());
  }
  bytes.remove_prefix(ReplyMagic.size());
  if (!bytes.starts_with(implementation) || bytes.size() == implementation.size())
    throw Error("worker", "execution worker implementation mismatch");
  bytes.remove_prefix(implementation.size());
  auto code = static_cast<unsigned char>(bytes.front());
  bytes.remove_prefix(1);
  if (code) {
    constexpr std::string_view reasons[]{"",      "division", "assertion",
                                         "depth", "bounds",   "variant"};
    NodeID id;
    if (code >= std::size(reasons) || bytes.size() != 3 + id.bytes.size() ||
        static_cast<unsigned char>(bytes.front()) >= count)
      throw Error("worker", "invalid worker guard reply");
    std::copy_n(bytes.begin() + 1, id.bytes.size(), id.bytes.begin());
    size_t site =
        (static_cast<unsigned char>(bytes[17]) << 8) | static_cast<unsigned char>(bytes[18]);
    if (site > MaxExpressionOperations || (code == 3 && site))
      throw Error("worker", "invalid worker guard site");
    std::string reason(reasons[code]);
    throw GuardFailure(reason, reason + " guard failed", id.str(),
                       static_cast<unsigned char>(bytes.front()), site);
  }
  if (bytes.size() != 2 + count * width * 8 ||
      static_cast<unsigned char>(bytes[0]) != count - 1 ||
      static_cast<unsigned char>(bytes[1]) != width)
    throw Error("worker", "unexpected worker result shape");
  bytes.remove_prefix(2);
  Array results;
  results.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    Array row;
    row.reserve(width);
    for (size_t j = 0; j < width; ++j) {
      uint64_t bits = 0;
      for (unsigned char byte : bytes.substr(0, 8))
        bits = (bits << 8) | byte;
      row.emplace_back(std::bit_cast<int64_t>(bits));
      bytes.remove_prefix(8);
    }
    results.emplace_back(std::move(row));
  }
  return results;
}
} // namespace graphc::protocol
