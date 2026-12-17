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
  enum class Kind { Integer, Boolean, Array, Record, Enum, Result, Float, Vector, String };
  enum class Scalar { I64, Bool, I8, I16, I32, U8, U16, U32, U64, F32, F64 };
  using enum Scalar;

  Type(Scalar s = I64)
      : tag(s == Bool              ? Kind::Boolean
            : s == F32 || s == F64 ? Kind::Float
                                   : Kind::Integer),
        primitive(s) {}
  static bool validLabel(std::string_view);
  using Resolver = std::function<Type(NodeID)>;
  static Type parse(const Value &, const Resolver &resolve = {});
  static Type array(Type item, size_t count);
  static Type vector(Type item, size_t capacity);
  static Type string(size_t capacity);
  static Type record(std::map<std::string, Type> fields);
  static Type enumeration(std::vector<std::string> labels);
  static Type result(Type success, Type failure);

  Kind kind() const { return tag; }
  bool scalar() const { return !shape; }
  bool sequence() const { return tag == Kind::Vector || tag == Kind::String; }
  bool numeric() const { return tag == Kind::Integer || tag == Kind::Float; }
  bool isSigned() const;
  unsigned bits() const;
  bool operator==(const Type &) const;
  size_t depth() const;
  size_t descriptorCost() const;
  size_t width() const;
  size_t length() const; // Declared capacity for vectors and strings.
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
  friend std::string_view name(const Type &);
  struct Shape;
  Kind tag;
  Scalar primitive = I64;
  std::shared_ptr<const Shape> shape;
  Type(Kind, Shape);
  void append(const Value &, std::vector<int64_t> &) const;
};

std::string_view name(const Type &);
Type type(std::string_view);
Type scalarType(const Value &);

} // namespace graphc
