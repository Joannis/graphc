#include "graphc/Semantics/Type.h"
#include <algorithm>
#include <set>

namespace graphc {
namespace {
using Kind = Type::Kind;

void require(bool valid, std::string message) {
  if (!valid)
    throw Error("type", std::move(message));
}

} // namespace

bool Type::validLabel(std::string_view s) {
  auto letter = [](char c) { return ('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z'); };
  return !s.empty() && s.size() <= 63 && letter(s.front()) &&
         std::all_of(s.begin(), s.end(),
                     [&](char c) { return letter(c) || c == '_' || ('0' <= c && c <= '9'); });
}

namespace {
Type parseType(const Value &v, size_t depth, const Type::Resolver &resolve) {
  if (depth > MaxTypeDepth)
    throw Error("limit", "structural type nesting exceeds 8");
  if (auto *s = std::get_if<std::string>(&v.data))
    return type(*s);
  auto &fields = v.object();
  if (fields.size() == 1 && fields.contains("ref")) {
    if (!resolve)
      throw Error("type", "expected a concrete type descriptor");
    return resolve(NodeID::parse(v.at("ref").string()));
  }
  if (fields.size() == 2 && fields.contains("array") && fields.contains("length")) {
    auto count = v.at("length").integer();
    require(count > 0 && count <= static_cast<int64_t>(MaxSlots),
            "array length must be 1..64");
    return Type::array(parseType(v.at("array"), depth + 1, resolve),
                       static_cast<size_t>(count));
  }
  if (fields.size() == 1 && fields.contains("record")) {
    auto &items = v.at("record").object();
    require(!items.empty() && items.size() <= MaxSlots, "expected 1..64 fields");
    std::map<std::string, Type> members;
    for (auto &[key, item] : items)
      members.emplace(key, parseType(item, depth + 1, resolve));
    return Type::record(std::move(members));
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
    auto success = parseType(v.at("ok"), depth + 1, resolve);
    auto failure = parseType(v.at("error"), depth + 1, resolve);
    return Type::result(std::move(success), std::move(failure));
  }
  throw Error("type", "expected i64, bool, array, record, enum or result type");
}
} // namespace

struct Type::Shape {
  size_t width, depth, count;
  std::vector<Type> parts;
  std::vector<std::string> labels;
  size_t cost = 48;
  bool operator==(const Shape &) const = default;
};

Type::Type(Kind k, Shape layout) : tag(k) {
  if (!layout.width || layout.width > MaxSlots)
    throw Error("limit", "a value may contain at most 64 scalar slots");
  if (layout.depth > MaxTypeDepth)
    throw Error("limit", "structural type nesting exceeds 8");
  // A conservative bound on a materialized descriptor. Arrays describe their
  // homogeneous element once. Repeating an enum expands all its labels.
  for (const auto &key : layout.labels) {
    require(validLabel(key), "field and case labels must match [A-Za-z][A-Za-z0-9_]{0,62}");
    layout.cost += 8 + key.size();
  }
  for (const auto &part : layout.parts)
    layout.cost += part.descriptorCost();
  shape = std::make_shared<const Shape>(std::move(layout));
}

Type Type::parse(const Value &v, const Resolver &resolve) { return parseType(v, 0, resolve); }
Type Type::array(Type item, size_t count) {
  require(count && count <= MaxSlots, "array length must be 1..64");
  return {Kind::Array, {item.width() * count, item.depth() + 1, count, {item}, {}}};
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

bool Type::operator==(const Type &other) const {
  return tag == other.tag &&
         (shape == other.shape || (shape && other.shape && *shape == *other.shape));
}
size_t Type::descriptorCost() const { return shape ? shape->cost : 16; }
size_t Type::depth() const { return shape ? shape->depth : 0; }
size_t Type::width() const { return shape ? shape->width : 1; }
size_t Type::length() const { return shape ? shape->count : 0; }
const std::vector<std::string> &Type::labels() const {
  static const std::vector<std::string> empty;
  return shape ? shape->labels : empty;
}
const Type &Type::part(size_t n) const {
  if (!shape || n >= length() || shape->parts.empty())
    throw Error("type", "invalid type component");
  return shape->parts.at(tag == Kind::Array ? 0 : n);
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
  if (tag == Kind::Array)
    return part(0).width() * n;
  size_t position = tag == Kind::Result ? 1 : 0;
  for (size_t i = 0; i < n; ++i)
    position += part(i).width();
  return position;
}
std::vector<Type::Scalar> Type::slots() const {
  if (scalar() || tag == Kind::Enum)
    return {tag == Kind::Boolean ? Bool : I64};
  std::vector<Scalar> slots;
  slots.reserve(width());
  if (tag == Kind::Result)
    slots.push_back(Bool);
  for (size_t i = 0; i < length(); ++i) {
    auto inner = part(i).slots();
    slots.insert(slots.end(), inner.begin(), inner.end());
  }
  return slots;
}

Value Type::value() const {
  if (scalar())
    return name(*this);
  if (tag == Kind::Array)
    return Object{{"array", part(0).value()}, {"length", length()}};
  if (tag == Kind::Enum)
    return Object{{"enum", Array(labels().begin(), labels().end())}};
  Object fields;
  for (size_t i = 0; i < length(); ++i)
    fields.emplace(labels()[i], part(i).value());
  if (tag == Kind::Record)
    return Object{{"record", std::move(fields)}};
  return fields;
}

void Type::append(const Value &v, std::vector<int64_t> &out) const {
  switch (tag) {
  case Kind::Integer:
    out.push_back(v.integer());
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
  case Kind::Record:
    require(v.object().size() == length(), "unexpected record fields");
    for (size_t i = 0; i < length(); ++i)
      part(i).append(v.at(labels()[i]), out);
    return;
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
  if (scalar())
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
  require(slots.size() == width(), "incorrect value slot count");
  if (tag == Kind::Integer)
    return slots[0];
  if (tag == Kind::Boolean || tag == Kind::Result)
    require(slots[0] == 0 || slots[0] == 1, "invalid Boolean slot");
  if (tag == Kind::Boolean)
    return slots[0] == 1;
  if (tag == Kind::Enum) {
    require(static_cast<uint64_t>(slots[0]) < length(), "unknown enumeration value");
    return labels().at(slots[0]);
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
  if (tag == Kind::Array) {
    Array result;
    for (size_t i = 0; i < length(); ++i)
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
    return "bool";
  case Kind::Integer:
    return "i64";
  case Kind::Array:
    return "array";
  case Kind::Record:
    return "record";
  case Kind::Enum:
    return "enum";
  case Kind::Result:
    return "result";
  }
  throw Error("type", "invalid type");
}
Type type(std::string_view s) {
  if (s == "i64")
    return Type::I64;
  if (s == "bool")
    return Type::Bool;
  throw Error("type", "unsupported type '" + std::string(s) + "'");
}
Type scalarType(const Value &value) {
  if (std::holds_alternative<bool>(value.data))
    return Type::Bool;
  if (std::holds_alternative<int64_t>(value.data))
    return Type::I64;
  throw Error("type", "expected i64 or bool");
}
} // namespace graphc
