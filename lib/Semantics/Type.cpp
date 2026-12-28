#include "graphc/Semantics/Type.h"
#include "../Graph/Operands.h"
#include "TypeReferences.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <llvm/Support/ConvertUTF.h>
#include <set>

namespace graphc {
namespace {
using Kind = Type::Kind;
struct ScalarInfo {
  Type::Scalar tag;
  std::string_view name;
  unsigned bits;
};
constexpr ScalarInfo Scalars[] = {
    {Type::I64, "i64", 64}, {Type::Bool, "bool", 1}, {Type::I8, "i8", 8},
    {Type::I16, "i16", 16}, {Type::I32, "i32", 32},  {Type::U8, "u8", 8},
    {Type::U16, "u16", 16}, {Type::U32, "u32", 32},  {Type::U64, "u64", 64},
    {Type::F32, "f32", 32}, {Type::F64, "f64", 64}};
static_assert([] {
  for (size_t i = 0; i < std::size(Scalars); ++i)
    if (static_cast<size_t>(Scalars[i].tag) != i)
      return false;
  return true;
}());

const ScalarInfo &info(Type::Scalar tag) {
  auto index = static_cast<size_t>(tag);
  if (index >= std::size(Scalars))
    throw Error("type", "invalid scalar type");
  return Scalars[index];
}

void require(bool valid, std::string message) {
  if (!valid)
    throw Error("type", std::move(message));
}

// Physical numeric slots always use the full i64 carrier. Integer slots
// must already have the appropriate extension to preserve value equality.
void checkInteger(const Type &type, int64_t word) {
  auto bits = type.bits();
  if (bits == 64)
    return;
  auto limit = int64_t{1} << (bits - type.isSigned());
  if (word < (type.isSigned() ? -limit : 0) || word >= limit)
    throw Error("type", "integer outside " + std::string(name(type)) + " range");
}

int64_t floatWord(const Type &type, const Value &v) {
  if (type == Type::F64) {
    auto n = v.real();
    return std::bit_cast<int64_t>(n == 0 ? 0.0 : n);
  }
  // Converting an integer via binary64 can double-round at f32 midpoints.
  if (auto n = std::get_if<int64_t>(&v.data))
    return std::bit_cast<uint32_t>(static_cast<float>(*n));
  if (auto n = std::get_if<uint64_t>(&v.data))
    return std::bit_cast<uint32_t>(static_cast<float>(*n));
  auto n = v.real();
  // Halfway between the largest finite binary32 and 2^128. Clamp
  // numbers that still round to the largest finite value before casting.
  require(std::abs(n) < 0x1.ffffffp127, "number outside f32 range");
  constexpr double max = std::numeric_limits<float>::max();
  float f = static_cast<float>(std::clamp(n, -max, max));
  return std::bit_cast<uint32_t>(f == 0 ? 0.0f : f);
}

void appendString(std::string_view text, size_t capacity, std::vector<int64_t> &out) {
  std::array<llvm::UTF32, MaxSlots> scalars;
  auto *end = scalars.data();
  auto *begin = reinterpret_cast<const llvm::UTF8 *>(text.data());
  auto status = llvm::ConvertUTF8toUTF32(&begin, begin + text.size(), &end, end + capacity,
                                         llvm::strictConversion);
  require(status != llvm::targetExhausted, "string exceeds capacity");
  require(status == llvm::conversionOK, "invalid UTF-8 string");
  out.push_back(end - scalars.data());
  out.insert(out.end(), scalars.data(), end);
  out.insert(out.end(), capacity - (end - scalars.data()), 0);
}

std::string expandString(std::span<const int64_t> points) {
  std::string result;
  for (auto n : points) {
    require(n >= 0 && n <= 0x10ffff && !(n >= 0xd800 && n <= 0xdfff),
            "invalid Unicode scalar value");
    char bytes[4], *end = bytes;
    require(llvm::ConvertCodePointToUTF8(static_cast<unsigned>(n), end),
            "invalid Unicode scalar value");
    result.append(bytes, end);
  }
  return result;
}

} // namespace

bool Type::validLabel(std::string_view s) { return detail::validLabel(s); }

namespace {
Type parseType(const Value &v, size_t depth, const Type::Resolver &resolve,
               size_t *pending = nullptr) {
  if (depth > MaxTypeDepth + 1)
    throw Error("limit", "structural type nesting exceeds 8");
  if (auto *s = std::get_if<std::string>(&v.data))
    return type(*s);
  auto &fields = v.object();
  if (fields.size() == 1 && fields.contains("ref")) {
    if (!resolve && !pending)
      throw Error("type", "expected a concrete type descriptor");
    auto id = NodeID::parse(v.at("ref").string());
    if (pending) {
      ++*pending;
      return Type::I64;
    }
    return resolve(id);
  }
  auto child = [&](const Value &value) {
    return parseType(value, depth + 1, resolve, pending);
  };
  size_t before = pending ? *pending : 0;
  if (fields.size() == 1 && fields.contains("vector"))
    return Type::vector(child(v.at("vector")));
  if (fields.size() == 1 && fields.contains("set"))
    return Type::set(child(v.at("set")));
  if (fields.size() == 1 && fields.contains("map")) {
    const auto &pair = v.at("map").array();
    require(pair.size() == 2, "expected map key and value types");
    auto key = child(pair[0]);
    auto value = child(pair[1]);
    return Type::map(std::move(key), std::move(value));
  }
  if (fields.size() == 1 && (fields.contains("view") || fields.contains("mut"))) {
    auto owner = child(fields.begin()->second);
    if (pending && *pending != before && owner == Type::I64)
      owner = Type::bytes(); // A reference or an as yet unboxed record.
    return fields.contains("view") ? Type::view(owner) : Type::mut(owner);
  }
  if (fields.size() == 2 && fields.contains("array") && fields.contains("length")) {
    auto count = v.at("length").integer();
    require(count > 0 && count <= static_cast<int64_t>(MaxSlots),
            "array length must be 1..64");
    return Type::array(child(v.at("array")), static_cast<size_t>(count));
  }
  if (fields.size() == 2 && fields.contains("vector") && fields.contains("capacity"))
    return Type::vector(child(v.at("vector")), v.at("capacity").unsignedInteger());
  if (fields.size() == 1 && fields.contains("string"))
    return Type::string(v.at("string").unsignedInteger());
  if (fields.size() == 1 && fields.contains("record")) {
    auto &items = v.at("record").object();
    require(!items.empty() && items.size() <= MaxSlots, "expected 1..64 fields");
    std::map<std::string, Type> members;
    for (auto &[key, item] : items)
      members.emplace(key, child(item));
    auto record = Type::record(std::move(members));
    // A reference can make this record an owner. Reserve its minimum
    // width in the enclosing shape until the declaration is available.
    return pending && *pending != before ? Type{Type::I64} : record;
  }
  if (fields.contains("variant") &&
      (fields.size() == 1 || (fields.size() == 2 && fields.contains("capacity")))) {
    Type::Cases cases;
    for (auto &[label, raw] : v.at("variant").object()) {
      auto &fields = cases[label];
      for (auto &[name, value] : raw.object())
        fields[name] = value == "self" ? std::nullopt : std::optional(child(value));
    }
    if (fields.contains("capacity"))
      require(v.at("capacity").unsignedInteger() >= 2,
              "expected a node capacity of 2 or more");
    return Type::variant(std::move(cases), fields.contains("capacity")
                                               ? v.at("capacity").unsignedInteger()
                                               : 0);
  }
  if (fields.size() == 1 && fields.contains("enum")) {
    auto &items = v.at("enum").array();
    require(!items.empty() && items.size() <= MaxSlots, "expected 1..64 enum cases");
    std::vector<std::string> labels;
    for (auto &item : items)
      labels.push_back(item.string());
    return Type::enumeration(std::move(labels));
  }
  if (fields.size() == 2 && fields.contains("ok") && fields.contains("error")) {
    auto success = child(v.at("ok"));
    auto failure = child(v.at("error"));
    return Type::result(std::move(success), std::move(failure));
  }
  throw Error("type", "expected a scalar, structural value, collection or borrow type");
}
} // namespace

void detail::checkLayoutSyntax(const Value &layout) {
  size_t pending = 0;
  (void)parseType(layout, 0, {}, &pending);
}

struct Type::Shape {
  size_t width, depth, count;
  std::vector<Type> parts;
  std::vector<std::string> labels;
  size_t cost = 48;
  bool boxed = false;
  std::vector<std::vector<CaseField>> cases{};
  size_t capacity = 1;
  bool operator==(const Shape &) const = default;
};

Type::Type(Kind k, Shape layout) : tag(k) {
  if (!layout.width || layout.width > MaxSlots)
    throw Error("limit", "a value may contain at most 64 scalar slots");
  if (layout.depth > MaxTypeDepth + borrowed())
    throw Error("limit", "structural type nesting exceeds 8");
  // A conservative bound on a materialized descriptor. Arrays describe their
  // homogeneous element once. Repeating an enum expands all its labels.
  for (const auto &key : layout.labels) {
    require(validLabel(key), "field and case labels must match [A-Za-z][A-Za-z0-9_]{0,62}");
    layout.cost += 8 + key.size();
  }
  for (const auto &part : layout.parts) {
    if (borrowed())
      require(part.owner(), "a borrow requires an owned collection type");
    else if (part.indirect()) {
      require(part.owner() && (k == Kind::Record || k == Kind::DynamicVector ||
                               k == Kind::Set || k == Kind::Map),
              "only dynamic containers and records can hold owned fields");
      if (k == Kind::Record)
        layout.boxed = true;
    }
    layout.cost += part.descriptorCost();
    // One slot can own an entire row. Bound the expanded descriptor
    // before serializing repeated references to shared subtrees.
    if (layout.cost > MaxDescriptorCost)
      throw Error("limit", "expanded type descriptor exceeds 4 MiB");
  }
  if (k == Kind::Set || k == Kind::Map)
    require(!layout.parts.front().owner() || layout.parts.front().kind() == Kind::Text,
            "a key must be inline or an owned string");
  shape = std::make_shared<const Shape>(std::move(layout));
}

Type Type::parse(const Value &v, const Resolver &resolve) { return parseType(v, 0, resolve); }
Type Type::array(Type item, size_t count) {
  require(count && count <= MaxSlots, "array length must be 1..64");
  return {Kind::Array, {item.width() * count, item.depth() + 1, count, {item}, {}}};
}
Type Type::vector(Type item, size_t capacity) {
  require(capacity && capacity < MaxSlots, "vector capacity must be 1..63");
  return {Kind::Vector,
          {1 + item.width() * capacity, item.depth() + 1, capacity, {item}, {}}};
}
Type Type::string(size_t capacity) {
  require(capacity && capacity < MaxSlots, "string capacity must be 1..63");
  return {Kind::String, {1 + capacity, 1, capacity, {I64}, {}}};
}
Type Type::vector(Type item) {
  return {Kind::DynamicVector, {1, item.depth() + 1, 1, {item}, {}}};
}
Type Type::string() { return {Kind::Text, {1, 1, 1, {I64}, {}}}; }
Type Type::bytes() { return {Kind::Bytes, {1, 1, 1, {I64}, {}}}; }
Type Type::map(Type key, Type value) {
  require(key.width() + value.width() <= MaxSlots, "map entry exceeds 64 inline slots");
  return {Kind::Map, {1, std::max(key.depth(), value.depth()) + 1, 2, {key, value}, {}}};
}
Type Type::set(Type key) { return {Kind::Set, {1, key.depth() + 1, 1, {key}, {}}}; }
Type Type::view(Type owner) { return {Kind::View, {3, owner.depth() + 1, 1, {owner}, {}}}; }
Type Type::mut(Type owner) { return {Kind::Mut, {1, owner.depth() + 1, 1, {owner}, {}}}; }
Type Type::range() { return {Kind::Range, {2, 1, 1, {I64}, {}}}; }

Type Type::element() const {
  const auto &store = storage();
  if (store.kind() == Kind::Map)
    return record({{"key", store.part(0)}, {"value", store.part(1)}});
  return store.part(0);
}
Type Type::record(std::map<std::string, Type> fields) {
  require(!fields.empty() && fields.size() <= MaxSlots, "expected 1..64 fields");
  Shape layout{0, 0, fields.size(), {}, {}};
  for (auto &[key, value] : fields) {
    layout.width += value.width();
    layout.depth = std::max(layout.depth, value.depth() + 1);
    layout.labels.push_back(key);
    layout.parts.push_back(value);
  }
  return {Kind::Record, std::move(layout)};
}
Type Type::enumeration(std::vector<std::string> labels) {
  require(!labels.empty() && labels.size() <= MaxSlots, "expected 1..64 enum cases");
  require(std::set<std::string>(labels.begin(), labels.end()).size() == labels.size(),
          "duplicate enum case");
  return {Kind::Enum, {1, 1, labels.size(), {}, std::move(labels)}};
}
Type Type::result(Type success, Type failure) {
  return {Kind::Result,
          {1 + success.width() + failure.width(),
           1 + std::max(success.depth(), failure.depth()),
           2,
           {success, failure},
           {"ok", "error"}}};
}

Type Type::variant(Cases cases, size_t capacity) {
  require(!cases.empty() && cases.size() <= MaxSlots, "expected 1..64 variant cases");
  require(capacity <= MaxSlots, "variant capacity exceeds slot limit");
  Shape layout{1, 1, 0, {}, {}};
  bool leaf = false;
  size_t maximumChildren = 0;
  for (auto &[tag, members] : cases) {
    require(members.size() <= MaxSlots, "too many fields in variant case");
    layout.labels.push_back(tag);
    auto &fields = layout.cases.emplace_back();
    size_t children = 0;
    for (auto &[key, type] : members) {
      require(validLabel(key), "invalid variant field label");
      layout.cost += 16 + key.size();
      if (!type) {
        fields.push_back({key, MaxSlots});
        ++children;
        continue;
      }
      require(!type->indirect(), "variant fields must be inline values or self");
      fields.push_back({key, layout.count++});
      layout.width += type->width();
      layout.depth = std::max(layout.depth, type->depth() + 1);
      layout.parts.push_back(*type);
    }
    leaf |= children == 0;
    maximumChildren = std::max(maximumChildren, children);
  }
  require(leaf, "recursive variant needs at least one base case");
  if (maximumChildren) {
    require(capacity > maximumChildren,
            "variant capacity must fit each case and its children");
    layout.capacity = capacity;
    layout.width = (layout.width + 1) * capacity;
  } else
    require(!capacity, "capacity is only valid for a recursive variant");
  return {Kind::Variant, std::move(layout)};
}
const std::vector<Type::CaseField> &Type::caseFields(size_t n) const {
  require(tag == Kind::Variant && n < shape->cases.size(), "invalid variant case");
  return shape->cases[n];
}
size_t Type::nodeCapacity() const {
  require(tag == Kind::Variant, "expected a variant");
  return shape->capacity;
}

bool Type::isSigned() const {
  return tag == Kind::Integer &&
         (primitive == I8 || primitive == I16 || primitive == I32 || primitive == I64);
}
unsigned Type::bits() const {
  if (!scalar())
    throw Error("type", "expected a scalar type");
  return info(primitive).bits;
}
bool Type::operator==(const Type &other) const {
  return tag == other.tag && primitive == other.primitive &&
         (shape == other.shape || (shape && other.shape && *shape == *other.shape));
}
size_t Type::descriptorCost() const { return shape ? shape->cost : 16; }
size_t Type::depth() const { return shape ? shape->depth : 0; }
bool Type::boxed() const { return tag == Kind::Record && shape && shape->boxed; }
bool Type::nested() const {
  const auto &s = storage();
  return s.boxed() ||
         (s.owner() && (s.part(0).owner() || (s.kind() == Kind::Map && s.part(1).owner())));
}
uint64_t Type::ownerMask() const {
  const auto &s = storage();
  if (!s.owner())
    return 0;
  uint64_t mask = 0;
  size_t position = 0;
  for (size_t i = 0; i < s.length(); ++i) {
    const auto &part = s.part(i);
    if (part.owner())
      mask |= uint64_t{1} << position;
    position += part.width();
  }
  return mask;
}
size_t Type::width() const { return shape && !boxed() ? shape->width : 1; }
size_t Type::length() const { return shape ? shape->count : 0; }
const std::vector<std::string> &Type::labels() const {
  static const std::vector<std::string> empty;
  return shape ? shape->labels : empty;
}
const Type &Type::part(size_t n) const {
  if (!shape || n >= length() || shape->parts.empty())
    throw Error("type", "invalid type component");
  return shape->parts.at(tag == Kind::Array || sequence() ? 0 : n);
}
size_t Type::index(std::string_view field) const {
  auto &names = labels();
  auto found = std::find(names.begin(), names.end(), field);
  if (found == names.end())
    throw Error("type", "unknown field or case '" + std::string(field) + "'");
  return static_cast<size_t>(found - names.begin());
}
size_t Type::offset(size_t n) const {
  (void)part(n);
  if (tag == Kind::Array || sequence())
    return part(0).width() * n + sequence();
  size_t position = tag == Kind::Variant ? 1 + recursive() : tag == Kind::Result ? 1 : 0;
  for (size_t i = 0; i < n; ++i)
    position += part(i).width();
  return position;
}
std::vector<Type::Scalar> Type::slots() const {
  if (indirect())
    return std::vector<Scalar>(width(), I64);
  if (scalar() || tag == Kind::Enum)
    return {tag == Kind::Boolean ? Bool : I64};
  std::vector<Scalar> slots;
  slots.reserve(width());
  if (tag == Kind::Variant)
    slots.insert(slots.end(), 1 + recursive(), I64);
  if (tag == Kind::Result)
    slots.push_back(Bool);
  if (sequence())
    slots.push_back(I64);
  for (size_t i = 0; i < length(); ++i) {
    auto inner = part(i).slots();
    slots.insert(slots.end(), inner.begin(), inner.end());
  }
  if (recursive()) {
    auto row = slots;
    for (size_t i = 1; i < nodeCapacity(); ++i)
      slots.insert(slots.end(), row.begin(), row.end());
  }
  return slots;
}

Value Type::value() const {
  if (scalar() || tag == Kind::Text || tag == Kind::Bytes || tag == Kind::Range)
    return name(*this);
  if (tag == Kind::Map)
    return Object{{"map", Array{part(0).value(), part(1).value()}}};
  if (collection() && !boxed())
    return Object{{std::string(name(*this)), part(0).value()}};
  if (tag == Kind::Array)
    return Object{{"array", part(0).value()}, {"length", length()}};
  if (tag == Kind::Vector)
    return Object{{"vector", part(0).value()}, {"capacity", length()}};
  if (tag == Kind::String)
    return Object{{"string", length()}};
  if (tag == Kind::Enum)
    return Object{{"enum", Array(labels().begin(), labels().end())}};
  if (tag == Kind::Variant) {
    Object cases;
    for (size_t i = 0; i < labels().size(); ++i) {
      Object members;
      for (auto &field : caseFields(i))
        members[field.label] = field.self() ? Value("self") : part(field.index).value();
      cases[labels()[i]] = std::move(members);
    }
    Object descriptor{{"variant", std::move(cases)}};
    if (recursive())
      descriptor["capacity"] = nodeCapacity();
    return descriptor;
  }
  Object fields;
  for (size_t i = 0; i < length(); ++i)
    fields.emplace(labels()[i], part(i).value());
  if (tag == Kind::Record)
    return Object{{"record", std::move(fields)}};
  return fields;
}

void Type::append(const Value &v, std::vector<int64_t> &out) const {
  switch (tag) {
  default:
    throw Error("type", "a memory descriptor cannot be constructed from inline words");
  case Kind::Integer: {
    auto word = isSigned() ? v.integer() : std::bit_cast<int64_t>(v.unsignedInteger());
    checkInteger(*this, word);
    out.push_back(word);
    return;
  }
  case Kind::Float:
    out.push_back(floatWord(*this, v));
    return;
  case Kind::Boolean:
    out.push_back(v.boolean());
    return;
  case Kind::Enum:
    out.push_back(static_cast<int64_t>(index(v.string())));
    return;
  case Kind::Array:
    require(v.array().size() == length(), "unexpected array length");
    for (auto &item : v.array())
      part(0).append(item, out);
    return;
  case Kind::Vector:
    require(v.array().size() <= length(), "vector exceeds capacity");
    out.push_back(static_cast<int64_t>(v.array().size()));
    for (auto &item : v.array())
      part(0).append(item, out);
    out.insert(out.end(), (length() - v.array().size()) * part(0).width(), 0);
    return;
  case Kind::String:
    appendString(v.string(), length(), out);
    return;
  case Kind::Record:
    require(v.object().size() == length(), "unexpected record fields");
    for (size_t i = 0; i < length(); ++i)
      part(i).append(v.at(labels()[i]), out);
    return;
  case Kind::Variant: {
    size_t start = out.size(), stride = nodeWidth();
    // Row order is preorder. A child always occupies one contiguous subtree.
    auto write = [&](auto &self, const Value &node) -> void {
      require(out.size() - start < width(), "variant exceeds node capacity");
      require(node.object().size() == 1, "expected one variant case");
      auto &[tag, payload] = *node.object().begin();
      size_t which = index(tag), base = out.size();
      auto &fields = caseFields(which);
      require(payload.object().size() == fields.size(), "wrong variant field count");
      out.resize(base + stride, 0);
      out[base] = which;
      for (auto &field : fields) {
        auto &value = payload.at(field.label);
        if (field.self())
          self(self, value);
        else {
          auto words = part(field.index).flatten(value);
          std::copy(words.begin(), words.end(), out.begin() + base + offset(field.index));
        }
      }
      if (recursive())
        out[base + 1] = (out.size() - base) / stride;
    };
    write(write, v);
    out.resize(start + width(), 0);
    return;
  }
  case Kind::Result: {
    require(v.object().size() == 1, "expected exactly one of ok or error");
    auto which = index(v.object().begin()->first);
    out.push_back(which == 0);
    for (size_t i = 0; i < 2; ++i) {
      if (i == which)
        part(i).append(v.at(labels()[i]), out);
      else
        out.insert(out.end(), part(i).width(), 0);
    }
    return;
  }
  }
}

void Type::validate(const Value &v) const {
  if (collection())
    (void)encodeCollection(v);
  else if (*this == I64 || *this == Bool)
    require(scalarType(v) == *this, "expected " + std::string(name(*this)));
  else
    (void)flatten(v);
}
std::vector<int64_t> Type::flatten(const Value &v) const {
  std::vector<int64_t> slots;
  slots.reserve(width());
  append(v, slots);
  return slots;
}
Value Type::expand(std::span<const int64_t> slots) const {
  require(!indirect(), "a memory descriptor cannot be expanded as inline words");
  require(slots.size() == width(), "incorrect value slot count");
  if (tag == Kind::Integer) {
    checkInteger(*this, slots[0]);
    if (isSigned())
      return slots[0];
    return std::bit_cast<uint64_t>(slots[0]);
  }
  if (tag == Kind::Float) {
    if (*this == F32)
      require(std::in_range<uint32_t>(slots[0]), "invalid f32 slot");
    double n = *this == F32 ? std::bit_cast<float>(static_cast<uint32_t>(slots[0]))
                            : std::bit_cast<double>(slots[0]);
    require(std::isfinite(n) && !(n == 0 && std::signbit(n)), "invalid floating-point slot");
    return n;
  }
  if (tag == Kind::Boolean || tag == Kind::Result)
    require(slots[0] == 0 || slots[0] == 1, "invalid Boolean slot");
  if (tag == Kind::Boolean)
    return slots[0] == 1;
  if (tag == Kind::Enum) {
    require(static_cast<uint64_t>(slots[0]) < length(), "unknown enumeration value");
    return labels().at(slots[0]);
  }
  if (tag == Kind::Variant) {
    size_t cursor = 0;
    auto read = [&](auto &self) -> Value {
      require(cursor < width(), "variant child outside tree");
      size_t base = cursor;
      auto which = static_cast<uint64_t>(slots[base]);
      auto &fields = caseFields(which);
      cursor += nodeWidth();
      Object data;
      for (auto &field : fields) {
        if (field.self())
          data[field.label] = self(self);
        else
          data[field.label] = part(field.index)
                                  .expand(slots.subspan(base + offset(field.index),
                                                        part(field.index).width()));
      }
      return Object{{labels()[which], std::move(data)}};
    };
    auto result = read(read);
    // Check subtree lengths, inactive payloads and trailing padding together.
    require(std::ranges::equal(flatten(result), slots), "noncanonical variant frame");
    return result;
  }
  auto item = [&](size_t i) {
    return part(i).expand(slots.subspan(offset(i), part(i).width()));
  };
  if (tag == Kind::Result) {
    size_t i = slots[0] == 1 ? 0 : 1;
    auto unused = slots.subspan(offset(1 - i), part(1 - i).width());
    require(std::all_of(unused.begin(), unused.end(), [](auto n) { return n == 0; }),
            "inactive result slots must be zero");
    return Object{{labels()[i], item(i)}};
  }
  if (tag == Kind::Array || sequence()) {
    size_t count = length();
    if (sequence()) {
      require(static_cast<uint64_t>(slots[0]) <= length(), "invalid sequence length");
      count = static_cast<size_t>(slots[0]);
      auto unused = slots.subspan(1 + count * part(0).width());
      require(std::all_of(unused.begin(), unused.end(), [](auto n) { return n == 0; }),
              "inactive sequence slots must be zero");
      if (tag == Kind::String)
        return expandString(slots.subspan(1, count));
    }
    Array result;
    for (size_t i = 0; i < count; ++i)
      result.push_back(item(i));
    return result;
  }
  Object record;
  for (size_t i = 0; i < length(); ++i)
    record.emplace(labels()[i], item(i));
  return record;
}

std::string_view name(const Type &type) {
  switch (type.kind()) {
  case Kind::Boolean:
  case Kind::Integer:
  case Kind::Float:
    return info(type.primitive).name;
  case Kind::Vector:
  case Kind::DynamicVector:
    return "vector";
  case Kind::String:
  case Kind::Text:
    return "string";
  case Kind::Bytes:
    return "bytes";
  case Kind::Map:
    return "map";
  case Kind::Set:
    return "set";
  case Kind::View:
    return "view";
  case Kind::Mut:
    return "mut";
  case Kind::Range:
    return "range";
  case Kind::Array:
    return "array";
  case Kind::Record:
    return "record";
  case Kind::Enum:
    return "enum";
  case Kind::Result:
    return "result";
  case Kind::Variant:
    return "variant";
  }
  throw Error("type", "invalid type");
}
Type type(std::string_view s) {
  if (s == "bytes")
    return Type::bytes();
  if (s == "string")
    return Type::string();
  if (s == "range")
    return Type::range();
  for (auto &scalar : Scalars)
    if (s == scalar.name)
      return scalar.tag;
  throw Error("type", "unsupported type '" + std::string(s) + "'");
}
Type scalarType(const Value &value) {
  if (std::holds_alternative<bool>(value.data))
    return Type::Bool;
  if (std::holds_alternative<int64_t>(value.data))
    return Type::I64;
  if (std::holds_alternative<uint64_t>(value.data))
    return Type::U64;
  if (std::holds_alternative<double>(value.data))
    return Type::F64;
  throw Error("type", "expected a number or bool");
}
} // namespace graphc
