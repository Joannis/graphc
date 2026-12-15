#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <algorithm>
#include <llvm/Support/BLAKE3.h>
#include <random>

namespace graphc {
namespace {
constexpr std::string_view Hex = "0123456789abcdef";

template <size_t N> std::string print(const std::array<uint8_t, N> &bytes) {
  std::string result;
  result.reserve(2 * N);
  for (uint8_t b : bytes) {
    result.push_back(Hex[b >> 4]);
    result.push_back(Hex[b & 15]);
  }
  return result;
}

template <size_t N> std::array<uint8_t, N> unhex(std::string_view s) {
  if (s.size() != 2 * N)
    throw Error("identity", "invalid hex length");
  std::array<uint8_t, N> out;
  for (size_t i = 0; i < N; ++i) {
    auto hi = Hex.find(s[2 * i]), lo = Hex.find(s[2 * i + 1]);
    if (hi == Hex.npos || lo == Hex.npos)
      throw Error("identity", "expected lowercase hex");
    out[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return out;
}

NodeID withVersion(NodeID id, uint8_t version) {
  id.bytes[6] = (id.bytes[6] & 15) | (version << 4);
  id.bytes[8] = (id.bytes[8] & 63) | 128;
  return id;
}
} // namespace

std::string Digest::hex() const { return print(bytes); }
Digest Digest::parse(std::string_view s) { return {unhex<32>(s)}; }

std::string NodeID::str() const {
  auto s = print(bytes);
  for (auto pos : {20, 16, 12, 8})
    s.insert(pos, 1, '-');
  return s;
}
NodeID NodeID::parse(std::string_view s) {
  if (s.size() != 36 || s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-')
    throw Error("identity", "invalid UUID");
  std::string hex(s);
  for (auto pos : {23, 18, 13, 8})
    hex.erase(pos, 1);
  return {unhex<16>(hex)};
}
NodeID NodeID::random() {
  std::random_device random;
  std::uniform_int_distribution<unsigned> byte(0, 255);
  NodeID id;
  for (auto &b : id.bytes)
    b = static_cast<uint8_t>(byte(random));
  return withVersion(id, 4);
}
NodeID NodeID::named(std::string_view name) {
  auto digest = hash("uuid", name);
  NodeID id;
  std::copy_n(digest.bytes.begin(), id.bytes.size(), id.bytes.begin());
  return withVersion(id, 8);
}

Digest hash(std::string_view domain, std::string_view bytes) {
  if (domain.empty() || domain.size() > 255)
    throw Error("identity", "invalid digest domain");
  llvm::BLAKE3 hasher;
  hasher.update(llvm::StringRef("GraphC\x01"));
  uint8_t length = static_cast<uint8_t>(domain.size());
  hasher.update(llvm::ArrayRef<uint8_t>(&length, 1));
  hasher.update(llvm::StringRef(domain));
  hasher.update(llvm::StringRef(bytes));
  return {hasher.final()};
}
} // namespace graphc
