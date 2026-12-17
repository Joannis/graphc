#pragma once

#include <concepts>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace graphc {

struct DiagnosticLocation {
  std::string field, path, operation;
};

struct Error : std::runtime_error {
  std::string code;
  std::string node;
  std::optional<DiagnosticLocation> location;
  Error atNode(std::string id) const {
    auto copy = *this;
    if (copy.node.empty())
      copy.node = std::move(id);
    return copy;
  }
  Error(std::string code, std::string message, std::string node = {})
      : std::runtime_error(std::move(message)), code(std::move(code)), node(std::move(node)) {
  }
};

// The graph data model is independent of wire JSON, LLVM and MLIR. Use the
// original signed representation for every integer that fits. Only larger
// unsigned integers and finite binary64 values require the extended encoding.
struct Value {
  using Array = std::vector<Value>;
  using Object = std::map<std::string, Value, std::less<>>;
  using Storage = std::variant<std::monostate, bool, int64_t, std::string, Array, Object,
                               uint64_t, double>;
  Storage data;

  Value() = default;
  Value(double);
  Value(bool b) : data(b) {}
  template <std::integral T> Value(T n) {
    if (std::in_range<int64_t>(n))
      data = static_cast<int64_t>(n);
    else if (std::in_range<uint64_t>(n))
      data = static_cast<uint64_t>(n);
    else
      throw Error("range", "integer exceeds 64-bit range");
  }
  Value(std::string s) : data(std::move(s)) {}
  Value(std::string_view s) : data(std::string(s)) {}
  Value(const char *s) : data(std::string(s)) {}
  Value(Array a) : data(std::move(a)) {}
  Value(Object o) : data(std::move(o)) {}

  bool operator==(const Value &) const = default;
  bool isNull() const { return std::holds_alternative<std::monostate>(data); }
  bool boolean() const;
  int64_t integer() const;
  uint64_t unsignedInteger() const;
  double real() const;
  const std::string &string() const;
  const Array &array() const;
  const Object &object() const;
  const Value *find(std::string_view key) const;
  const Value &at(std::string_view key) const;
};
using Array = Value::Array;
using Object = Value::Object;

std::string encode(const Value &value);
Value decode(std::string_view bytes);

} // namespace graphc
