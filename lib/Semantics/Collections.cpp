#include "graphc/Semantics/Storage.h"
#include "graphc/Semantics/Type.h"
#include <algorithm>
#include <array>
#include <bit>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/ConvertUTF.h>
#include <llvm/Support/Endian.h>
#include <set>

namespace graphc {
namespace {
using Kind = Type::Kind;

void appendWord(std::string &bytes, uint64_t word, size_t width) {
  for (size_t i = width; i; --i)
    bytes.push_back(static_cast<char>(word >> ((i - 1) * 8)));
}

uint64_t read(std::string_view bytes) {
  if (bytes.size() == 8)
    return llvm::support::endian::read64be(bytes.data());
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
  if (type.kind() == Kind::Variant)
    total = (total + 1) * type.nodeCapacity();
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
  case Kind::Record:
    if (!t.boxed())
      throw Error("type", "expected an owned record");
    return gc_format(GC_RECORD, t.offset(t.length() - 1) + t.part(t.length() - 1).width(), 0);
  case Kind::DynamicVector:
    return gc_format(GC_VECTOR, t.part(0).width(), 0) |
           (t.part(0).owner() ? GC_OWNS_ITEM : 0);
  case Kind::Map:
    return gc_format(GC_MAP, t.part(0).width() + t.part(1).width(), t.part(0).width()) |
           (t.part(0).owner() ? GC_OWNS_KEY : 0) | (t.part(1).owner() ? GC_OWNS_ITEM : 0);
  case Kind::Set:
    return gc_format(GC_SET, t.part(0).width(), t.part(0).width()) |
           (t.part(0).owner() ? GC_OWNS_KEY : 0);
  default:
    throw Error("type", "expected a collection descriptor");
  }
}

size_t Type::collectionCount(std::string_view bytes) const {
  if (!nested())
    return bytes.size() / gc_stride(storageFormat());
  if (bytes.size() < 16)
    throw Error("type", "truncated collection header");
  auto count = read(bytes.substr(0, 8));
  if (count > (bytes.size() - 16) / gc_stride(storageFormat()) ||
      (storage().boxed() && count != 1) || read(bytes.substr(8, 8)) != ownerMask())
    throw Error("type", "invalid nested collection layout");
  return count;
}

namespace {
void account(CollectionUsage *usage, size_t count, uint64_t format) {
  if (usage) {
    usage->bytes += GC_DESCRIPTOR_BYTES + count * gc_cost(format);
    ++usage->allocations;
  }
}

// A nested transfer is a tree of lengths and canonical values. The mask
// only describes which physical slots contain children. Every type and
// every offset is checked again against the graph on the receiving side.
std::string encodeTree(const Type &t, const Value &value, CollectionUsage *charged) {
  auto format = t.storageFormat();
  size_t count = t.boxed() ? 1 : value.array().size();
  bound(count, gc_stride(format));
  account(charged, count, format);
  std::string bytes;
  appendWord(bytes, count, 8);
  appendWord(bytes, t.ownerMask(), 8);
  auto append = [&](const Type &part, const Value &v) {
    if (part.owner()) {
      auto contents = part.encodeCollection(v, charged);
      bound(bytes.size() + 16 + contents.size(), 1);
      appendWord(bytes, part.storageFormat(), 8);
      appendWord(bytes, contents.size(), 8);
      bytes += contents;
    } else {
      bound(bytes.size() + 8 * part.width(), 1);
      for (auto word : part.flatten(v))
        appendWord(bytes, static_cast<uint64_t>(word), 8);
    }
  };
  std::set<std::string> keys;
  for (size_t i = 0; i < count; ++i) {
    const auto &row = t.boxed() ? value : value.array()[i];
    if (t.boxed()) {
      if (row.object().size() != t.length())
        throw Error("type", "unexpected record fields");
      for (size_t field = 0; field < t.length(); ++field)
        append(t.part(field), row.at(t.labels()[field]));
    } else {
      bool map = t.kind() == Kind::Map;
      if (map && row.object().size() != 2)
        throw Error("type", "expected key and value");
      auto start = bytes.size();
      append(t.part(0), map ? row.at("key") : row);
      if (gc_keys(format) && !keys.insert(bytes.substr(start)).second)
        throw Error("type", "duplicate map or set key");
      if (map)
        append(t.part(1), row.at("value"));
    }
  }
  return bytes;
}

Value decodeTree(const Type &t, std::string_view bytes, size_t &available,
                 CollectionUsage *charged) {
  size_t count = t.collectionCount(bytes);
  bytes.remove_prefix(16);
  auto format = t.storageFormat();
  account(charged, count, format);
  auto take = [&](size_t n) {
    if (bytes.size() < n)
      throw Error("type", "truncated collection member");
    auto result = bytes.substr(0, n);
    bytes.remove_prefix(n);
    return result;
  };
  auto spend = [&](size_t amount) {
    if (amount > available)
      throw Error("limit", "too many expanded host values, serialize with the output effect");
    available -= amount;
  };
  auto next = [&](const Type &part) {
    if (part.owner()) {
      spend(1);
      if (read(take(8)) != part.storageFormat())
        throw Error("type", "incorrect nested collection format");
      auto n = read(take(8));
      return part.decodeCollection(take(n), &available, charged);
    }
    spend(expansion(part));
    std::array<int64_t, MaxSlots> words;
    for (size_t i = 0; i < part.width(); ++i)
      words[i] = std::bit_cast<int64_t>(read(take(8)));
    return part.expand(std::span(words).first(part.width()));
  };
  Value result;
  if (t.boxed()) {
    Object fields;
    for (size_t i = 0; i < t.length(); ++i)
      fields.emplace(t.labels()[i], next(t.part(i)));
    result = std::move(fields);
  } else {
    Array items;
    std::set<std::string_view> keys;
    for (size_t i = 0; i < count; ++i) {
      auto start = bytes;
      auto item = next(t.part(0));
      if (gc_keys(format) &&
          !keys.insert(start.substr(0, start.size() - bytes.size())).second)
        throw Error("type", "duplicate map or set key");
      if (t.kind() == Kind::Map) {
        spend(1);
        Object pair;
        pair.emplace("key", std::move(item));
        pair.emplace("value", next(t.part(1)));
        items.emplace_back(std::move(pair));
      } else {
        items.push_back(std::move(item));
      }
    }
    result = std::move(items);
  }
  if (!bytes.empty())
    throw Error("type", "trailing nested collection bytes");
  return result;
}
} // namespace

std::string Type::encodeCollection(const Value &value, CollectionUsage *charged) const {
  if (nested())
    return encodeTree(storage(), value, charged);
  auto format = storageFormat();
  auto stride = gc_stride(format);
  std::string bytes;
  auto complete = [&]() {
    account(charged, bytes.size() / stride, format);
    return std::move(bytes);
  };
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
    return complete();
  }
  if (gc_kind(format) == GC_TEXT) {
    const auto &text = value.string();
    if (text.empty())
      return complete();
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
    return complete();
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
  return complete();
}

Value Type::decodeCollection(std::string_view bytes, size_t *remaining,
                             CollectionUsage *charged) const {
  auto format = storageFormat();
  auto stride = gc_stride(format);
  bound(bytes.size(), 1);
  size_t local = MaxHostValues;
  auto &available = remaining ? *remaining : local;
  if (nested())
    return decodeTree(storage(), bytes, available, charged);
  if (gc_kind(format) != GC_TEXT)
    account(charged, bytes.size() / stride, format);
  if (bytes.size() % stride)
    throw Error("type", "partial collection element");
  if (gc_kind(format) == GC_BYTES)
    return Object{{"hex", llvm::toHex(bytes, true)}};
  if (gc_kind(format) == GC_TEXT) {
    std::string text;
    auto count = bytes.size() / stride;
    bool ascii = true;
    text.reserve(count);
    for (; !bytes.empty(); bytes.remove_prefix(4)) {
      auto scalar = read(bytes.substr(0, 4));
      ascii &= scalar < 128;
      char encoded[4], *end = encoded;
      if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff) ||
          !llvm::ConvertCodePointToUTF8(static_cast<unsigned>(scalar), end))
        throw Error("type", "invalid Unicode scalar in collection");
      text.append(encoded, end);
    }
    // The returned value can be backed by the invocation's immutable
    // input. Canonical transport bytes do not establish its arena charge.
    account(charged, ascii ? 0 : count, format);
    return text;
  }
  auto item = element();
  auto count = bytes.size() / stride;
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
