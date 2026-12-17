#include "graphc/Graph/Value.h"
#include <bit>
#include <cmath>
#include <limits>
#include <llvm/Support/JSON.h>

namespace graphc {
namespace {
template <class T> const T &get(const Value &v, const char *type) {
  if (const auto *result = std::get_if<T>(&v.data))
    return *result;
  throw Error("type", std::string("expected ") + type);
}

constexpr size_t MaxDepth = 128;
constexpr size_t MaxElements = 1'000'000;
constexpr size_t MaxBytes = 16 * 1024 * 1024;
constexpr std::string_view Magic = "GCV\x01";
constexpr std::string_view Extended = "GCV\x02";

[[noreturn]] void malformed(std::string message) {
  throw Error("encoding", std::move(message));
}

void checkText(std::string_view s) {
  if (!llvm::json::isUTF8(s))
    malformed("invalid UTF-8");
}

struct Encoder {
  std::string out{Magic};
  size_t remaining = MaxElements;
  void number(uint64_t n, unsigned count) {
    for (unsigned i = count; i > 0; --i)
      out.push_back(static_cast<char>((n >> ((i - 1) * 8)) & 255));
  }
  void text(std::string_view s) {
    if (s.size() > MaxBytes)
      malformed("string too large");
    checkText(s);
    number(s.size(), 4);
    out.append(s);
  }
  void write(const Value &v, size_t depth) {
    if (depth > MaxDepth || !remaining-- || out.size() > MaxBytes)
      malformed("value exceeds encoding limits");
    if (v.isNull()) {
      out.push_back(0);
    } else if (auto b = std::get_if<bool>(&v.data)) {
      out.push_back(*b ? 2 : 1);
    } else if (auto n = std::get_if<int64_t>(&v.data)) {
      out.push_back(3);
      number(std::bit_cast<uint64_t>(*n), 8);
    } else if (auto n = std::get_if<double>(&v.data)) {
      if (!std::isfinite(*n) || (*n == 0 && std::signbit(*n)))
        malformed("invalid floating-point representation");
      out[3] = Extended[3];
      out.push_back(7);
      number(std::bit_cast<uint64_t>(*n), 8);
    } else if (auto n = std::get_if<uint64_t>(&v.data)) {
      if (*n <= INT64_MAX)
        malformed("redundant unsigned representation");
      out[3] = Extended[3];
      out.push_back(8);
      number(*n, 8);
    } else if (auto s = std::get_if<std::string>(&v.data)) {
      out.push_back(4);
      text(*s);
    } else if (auto a = std::get_if<Array>(&v.data)) {
      out.push_back(5);
      number(a->size(), 4);
      for (const auto &element : *a)
        write(element, depth + 1);
    } else {
      out.push_back(6);
      number(v.object().size(), 4);
      for (const auto &[key, element] : v.object()) {
        text(key);
        write(element, depth + 1);
      }
    }
  }
};

struct Decoder {
  std::string_view in;
  bool extended = false;
  // Charge the root now. Containers charge all children, including the
  // not-yet-decoded siblings of the current element, before any reservation.
  size_t remaining = MaxElements - 1;
  std::string_view take(size_t n) {
    if (n > in.size())
      malformed("truncated value");
    auto result = in.substr(0, n);
    in.remove_prefix(n);
    return result;
  }
  uint64_t number(unsigned count) {
    uint64_t n = 0;
    for (unsigned char byte : take(count))
      n = (n << 8) | byte;
    return n;
  }
  std::string text() {
    auto s = take(number(4));
    checkText(s);
    return std::string(s);
  }
  Value read(size_t depth) {
    if (depth > MaxDepth)
      malformed("value exceeds decoding limits");
    auto tag = number(1);
    switch (tag) {
    case 0:
      return {};
    case 1:
      return false;
    case 2:
      return true;
    case 3:
      return std::bit_cast<int64_t>(number(8));
    case 4:
      return text();
    case 5:
    case 6:
      break;
    case 7: {
      extended = true;
      auto n = std::bit_cast<double>(number(8));
      if (!std::isfinite(n) || (n == 0 && std::signbit(n)))
        malformed("invalid floating-point representation");
      return n;
    }
    case 8: {
      extended = true;
      auto n = number(8);
      if (n <= INT64_MAX)
        malformed("redundant unsigned representation");
      return n;
    }
    default:
      malformed("unknown value tag");
    }
    auto count = number(4);
    // One byte for any value. Map entries also need a key length.
    if (count > remaining || count > in.size() / (tag == 5 ? 1 : 5))
      malformed("invalid collection size");
    remaining -= count;
    if (tag == 5) {
      Array a;
      a.reserve(count);
      for (size_t i = 0; i < count; ++i)
        a.emplace_back(read(depth + 1));
      return a;
    }
    Object o;
    for (size_t i = 0; i < count; ++i) {
      auto key = text();
      if (!o.empty() && key <= o.rbegin()->first)
        malformed("unsorted or duplicate key");
      o.emplace_hint(o.end(), std::move(key), read(depth + 1));
    }
    return o;
  }
};
} // namespace

Value::Value(double n) : data(n == 0 ? 0.0 : n) {
  if (!std::isfinite(n))
    throw Error("range", "expected a finite number");
}
bool Value::boolean() const { return get<bool>(*this, "boolean"); }
int64_t Value::integer() const { return get<int64_t>(*this, "integer"); }
uint64_t Value::unsignedInteger() const {
  if (auto n = std::get_if<uint64_t>(&data))
    return *n;
  auto n = integer();
  if (n < 0)
    throw Error("range", "expected an unsigned integer");
  return static_cast<uint64_t>(n);
}
double Value::real() const {
  if (auto n = std::get_if<double>(&data); n && std::isfinite(*n))
    return *n;
  if (auto n = std::get_if<uint64_t>(&data))
    return static_cast<double>(*n);
  if (auto n = std::get_if<int64_t>(&data))
    return static_cast<double>(*n);
  throw Error("type", "expected a finite number");
}
const std::string &Value::string() const { return get<std::string>(*this, "string"); }
const Array &Value::array() const { return get<Array>(*this, "array"); }
const Object &Value::object() const { return get<Object>(*this, "object"); }
const Value *Value::find(std::string_view key) const {
  auto it = object().find(key);
  return it == object().end() ? nullptr : &it->second;
}
const Value &Value::at(std::string_view key) const {
  if (auto p = find(key))
    return *p;
  throw Error("missing_field", "missing field '" + std::string(key) + "'");
}

std::string encode(const Value &v) {
  Encoder e;
  e.write(v, 0);
  if (e.out.size() > MaxBytes)
    malformed("encoded value too large");
  return std::move(e.out);
}

Value decode(std::string_view bytes) {
  if (bytes.size() > MaxBytes || (!bytes.starts_with(Magic) && !bytes.starts_with(Extended)))
    malformed("invalid size or encoding version");
  Decoder d{bytes.substr(Magic.size())};
  auto result = d.read(0);
  if (!d.in.empty())
    malformed("trailing bytes");
  if (d.extended != bytes.starts_with(Extended))
    malformed("noncanonical encoding version");
  return result;
}
} // namespace graphc
