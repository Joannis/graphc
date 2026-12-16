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

// The graph data model is independent of wire JSON, LLVM and MLIR. Floating point
// and implicit numeric conversions have no representation in encoding version 1.
struct Value {
  using Array = std::vector<Value>;
  using Object = std::map<std::string, Value, std::less<>>;
  using Storage = std::variant<std::monostate, bool, int64_t, std::string, Array, Object>;
  Storage data;

  Value() = default;
  template <std::floating_point T> Value(T) = delete;
  Value(bool b) : data(b) {}
  template <std::integral T> Value(T n) {
    if (!std::in_range<int64_t>(n))
      throw Error("range", "integer exceeds signed 64-bit range");
    data = static_cast<int64_t>(n);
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
