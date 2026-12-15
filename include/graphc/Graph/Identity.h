#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

namespace graphc {

struct Digest {
  std::array<uint8_t, 32> bytes{};
  auto operator<=>(const Digest &) const = default;
  std::string hex() const;
  static Digest parse(std::string_view str);
};

struct NodeID {
  std::array<uint8_t, 16> bytes{};
  auto operator<=>(const NodeID &) const = default;
  std::string str() const;
  static NodeID parse(std::string_view str);
  static NodeID random();
  // UUIDv8 deterministic identifiers for imports, fixtures and examples.
  static NodeID named(std::string_view name);
};

Digest hash(std::string_view domain, std::string_view bytes);

} // namespace graphc
