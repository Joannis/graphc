#include "graphc/Semantics/Storage.h"
#include "graphc/Semantics/Type.h"
#include <algorithm>
#include <array>
#include <bit>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/ConvertUTF.h>
#include <set>

namespace graphc {
namespace {
using Kind = Type::Kind;

void appendWord(std::string &bytes, uint64_t word, size_t width) {
  for (size_t i = width; i; --i)
    bytes.push_back(static_cast<char>(word >> ((i - 1) * 8)));
}

uint64_t read(std::string_view bytes) {
  uint64_t result = 0;
  for (unsigned char byte : bytes)
    result = (result << 8) | byte;
  return result;
}

void bound(size_t count, size_t stride) {
  if (count > MaxCollectionBytes / stride)
    throw Error("limit", "collection transfer exceeds 16 MiB");
}

// Bound materialization separately from compact storage. A deeply nested
// record of one integer costs more than one host Value.
size_t expansion(const Type &type) {
  if (type.scalar() || type.kind() == Kind::String || type.kind() == Kind::Enum)
    return 1;
  size_t total = 1;
  for (size_t i = 0; i < type.length(); ++i)
    total += expansion(type.part(i));
  return total;
}

void unique(std::set<std::string_view> &keys, std::string_view row, uint64_t format) {
  auto width = gc_keys(format) * 8;
  if (width && !keys.insert(row.substr(0, width)).second)
    throw Error("type", "duplicate map or set key");
}
} // namespace

uint64_t Type::storageFormat() const {
  static_assert(MaxSlots == GC_MAX_LANES);
  const auto &t = storage();
  switch (t.kind()) {
  case Kind::Bytes:
    return gc_format(GC_BYTES, 1, 0);
  case Kind::Text:
    return gc_format(GC_TEXT, 1, 0);
  case Kind::DynamicVector:
    return gc_format(GC_VECTOR, t.part(0).width(), 0);
  case Kind::Map:
    return gc_format(GC_MAP, t.part(0).width() + t.part(1).width(), t.part(0).width());
  case Kind::Set:
    return gc_format(GC_SET, t.part(0).width(), t.part(0).width());
  default:
    throw Error("type", "expected a collection descriptor");
  }
}

std::string Type::encodeCollection(const Value &value) const {
  auto format = storageFormat();
  auto stride = gc_stride(format);
  std::string bytes;
  if (gc_kind(format) == GC_BYTES) {
    if (value.object().size() != 1 || !value.find("hex"))
      throw Error("type", "expected a byte buffer with a hex field");
    const auto &hex = value.at("hex").string();
    bound(hex.size() / 2, 1);
    if (hex.size() % 2)
      throw Error("type", "expected pairs of hexadecimal digits");
    bytes.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
      auto a = llvm::hexDigitValue(hex[i]), b = llvm::hexDigitValue(hex[i + 1]);
      if (a > 15 || b > 15)
        throw Error("type", "invalid hexadecimal byte");
      bytes.push_back(static_cast<char>(a * 16 + b));
    }
    return bytes;
  }
  if (gc_kind(format) == GC_TEXT) {
    const auto &text = value.string();
    if (text.empty())
      return {};
    bound(text.size(), 1);
    // Transcode in fixed chunks. No second UTF-32 buffer proportional to
    // the input is needed alongside the big-endian transfer.
    std::array<llvm::UTF32, 256> points;
    auto *start = reinterpret_cast<const llvm::UTF8 *>(text.data());
    const auto *finish = start + text.size();
    bytes.reserve(std::min(text.size() * 4, MaxCollectionBytes));
    while (start != finish) {
      auto *end = points.data();
      auto status = llvm::ConvertUTF8toUTF32(
          &start, finish, &end, points.data() + points.size(), llvm::strictConversion);
      if (status != llvm::conversionOK && status != llvm::targetExhausted)
        throw Error("type", "invalid UTF-8 string");
      bound(bytes.size() / 4 + (end - points.data()), 4);
      for (auto *p = points.data(); p != end; ++p)
        appendWord(bytes, *p, 4);
    }
    return bytes;
  }
  auto item = element();
  const auto &values = value.array();
  bound(values.size(), stride);
  bytes.reserve(values.size() * stride);
  for (const auto &v : values)
    for (int64_t word : item.flatten(v))
      appendWord(bytes, static_cast<uint64_t>(word), 8);
  if (gc_keys(format)) {
    std::set<std::string_view> keys;
    for (size_t i = 0; i < bytes.size(); i += stride)
      unique(keys, std::string_view(bytes).substr(i, stride), format);
  }
  return bytes;
}

Value Type::decodeCollection(std::string_view bytes, size_t *remaining) const {
  auto format = storageFormat();
  auto stride = gc_stride(format);
  bound(bytes.size(), 1);
  if (bytes.size() % stride)
    throw Error("type", "partial collection element");
  if (gc_kind(format) == GC_BYTES)
    return Object{{"hex", llvm::toHex(bytes, true)}};
  if (gc_kind(format) == GC_TEXT) {
    std::string text;
    text.reserve(bytes.size() / 4);
    for (; !bytes.empty(); bytes.remove_prefix(4)) {
      auto scalar = read(bytes.substr(0, 4));
      char encoded[4], *end = encoded;
      if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff) ||
          !llvm::ConvertCodePointToUTF8(static_cast<unsigned>(scalar), end))
        throw Error("type", "invalid Unicode scalar in collection");
      text.append(encoded, end);
    }
    return text;
  }
  auto item = element();
  auto count = bytes.size() / stride;
  size_t local = MaxHostValues;
  auto &available = remaining ? *remaining : local;
  auto cost = expansion(item);
  if (count > available / cost)
    throw Error("limit", "too many expanded host values, serialize with the output effect");
  available -= count * cost;
  Array result;
  result.reserve(count);
  std::set<std::string_view> keys;
  std::vector<int64_t> slots(item.width());
  for (; !bytes.empty(); bytes.remove_prefix(stride)) {
    unique(keys, bytes.substr(0, stride), format);
    for (size_t i = 0; i < slots.size(); ++i)
      slots[i] = std::bit_cast<int64_t>(read(bytes.substr(i * 8, 8)));
    result.push_back(item.expand(slots));
  }
  return result;
}
} // namespace graphc
