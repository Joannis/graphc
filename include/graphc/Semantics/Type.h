#pragma once
#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <functional>
#include <memory>
#include <optional>
#include <span>

namespace graphc {
inline constexpr size_t MaxSlots = 64;
inline constexpr size_t MaxTypeDepth = 8;
inline constexpr size_t MaxDescriptorCost = 4 * 1024 * 1024;
inline constexpr size_t MaxCollectionBytes = 16 * 1024 * 1024;
inline constexpr size_t MaxHostValues = 1'000'000;

// Exact footprint at import. On export these are lower bounds because a
// returned tree can have spare capacity and other owners can have been freed.
struct CollectionUsage {
  size_t bytes = 0;
  size_t allocations = 0;
};

// Structural values travel inline. Collections have opaque, invocation-local
// descriptors. Only their validated contents can cross the worker boundary.
class Type {
public:
  enum class Kind {
    Integer,
    Boolean,
    Array,
    Record,
    Enum,
    Result,
    Float,
    Vector,
    String,
    DynamicVector,
    Text,
    Bytes,
    Map,
    Set,
    View,
    Mut,
    Range,
    Variant
  };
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
  static Type vector(Type item);
  static Type string();
  static Type bytes();
  static Type map(Type key, Type value);
  static Type set(Type key);
  static Type view(Type owner);
  static Type mut(Type owner);
  static Type range();
  static Type record(std::map<std::string, Type> fields);
  static Type enumeration(std::vector<std::string> labels);
  static Type result(Type success, Type failure);

  // Fields follow the same lexicographic evaluation order as records.
  // A self field denotes a complete subtree, never an address or ticket.
  struct CaseField {
    std::string label;
    size_t index;
    bool self() const { return index == MaxSlots; }
    bool operator==(const CaseField &) const = default;
  };
  using Cases = std::map<std::string, std::map<std::string, std::optional<Type>>>;
  static Type variant(Cases, size_t capacity);
  const std::vector<CaseField> &caseFields(size_t tag) const;
  size_t nodeCapacity() const;
  size_t nodeWidth() const { return width() / nodeCapacity(); }
  bool recursive() const { return tag == Kind::Variant && nodeCapacity() > 1; }

  Kind kind() const { return tag; }
  bool scalar() const { return !shape; }
  bool sequence() const { return tag == Kind::Vector || tag == Kind::String; }
  bool boxed() const;
  bool owner() const { return (tag >= Kind::DynamicVector && tag <= Kind::Set) || boxed(); }
  bool nested() const;
  uint64_t ownerMask() const;
  Type readType() const { return owner() ? view(*this) : *this; }
  bool borrowed() const { return tag == Kind::View || tag == Kind::Mut; }
  bool collection() const { return owner() || borrowed(); }
  bool indirect() const { return collection() || tag == Kind::Range; }
  const Type &storage() const { return borrowed() ? part(0) : *this; }
  Type element() const;
  uint64_t storageFormat() const;
  std::string encodeCollection(const Value &, CollectionUsage *usage = nullptr) const;
  size_t collectionCount(std::string_view) const;
  Value decodeCollection(std::string_view, size_t *remaining = nullptr,
                         CollectionUsage *usage = nullptr) const;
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
