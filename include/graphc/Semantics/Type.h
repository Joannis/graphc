#pragma once
#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <functional>
#include <memory>
#include <span>

namespace graphc {
inline constexpr size_t MaxSlots = 64;
inline constexpr size_t MaxTypeDepth = 8;

// Structural values have no addresses or mutable aliases. The same slot
// order is used by calls, the host bridge, property tests and proof witnesses.
class Type {
public:
  enum class Kind { Integer, Boolean, Array, Record, Enum, Result };
  enum class Scalar { I64, Bool };
  static constexpr Scalar I64 = Scalar::I64;
  static constexpr Scalar Bool = Scalar::Bool;

  Type(Scalar s = I64) : tag(s == I64 ? Kind::Integer : Kind::Boolean) {}
  static bool validLabel(std::string_view);
  using Resolver = std::function<Type(NodeID)>;
  static Type parse(const Value &, const Resolver &resolve = {});
  static Type array(Type item, size_t count);
  static Type record(std::map<std::string, Type> fields);
  static Type enumeration(std::vector<std::string> labels);
  static Type result(Type success, Type failure);

  Kind kind() const { return tag; }
  bool scalar() const { return !shape; }
  bool operator==(const Type &) const;
  size_t depth() const;
  size_t descriptorCost() const;
  size_t width() const;
  size_t length() const;
  const std::vector<std::string> &labels() const;
  const Type &part(size_t index) const;
  size_t index(std::string_view label) const;
  size_t offset(size_t index) const;
  std::vector<Scalar> slots() const;

  Value value() const;
  void validate(const Value &) const;
  std::vector<int64_t> flatten(const Value &) const;
  Value expand(std::span<const int64_t>) const;

private:
  struct Shape;
  Kind tag;
  std::shared_ptr<const Shape> shape;
  Type(Kind, Shape);
  void append(const Value &, std::vector<int64_t> &) const;
};

std::string_view name(const Type &);
Type type(std::string_view);
Type scalarType(const Value &);

} // namespace graphc
