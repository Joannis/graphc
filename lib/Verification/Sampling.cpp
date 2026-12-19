#include "Sampling.h"
#include "../Semantics/Sites.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Semantics/Storage.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <set>
#include <span>
#include <type_traits>

namespace graphc::detail {
namespace {
using Kind = Type::Kind;
constexpr size_t Boundaries = 5;
constexpr size_t CollectionWords = 128;

uint64_t mask(const Type &type) { return UINT64_MAX >> (64 - type.bits()); }
int64_t signedValue(const Type &type, uint64_t bits) {
  auto extra = 64 - type.bits();
  return std::bit_cast<int64_t>(bits << extra) >> extra;
}
Value integer(const Type &type, uint64_t bits) {
  return type.isSigned() ? Value(signedValue(type, bits)) : Value(bits & mask(type));
}
uint64_t raw(const Type &type, const Value &value) {
  return type.isSigned() ? static_cast<uint64_t>(value.integer()) : value.unsignedInteger();
}

uint64_t sampleBits(int64_t seed, size_t index, size_t argument) {
  auto digest = hash("test-sample", encode(Array{1, seed, index, argument}));
  uint64_t word = 0;
  for (size_t i = 0; i < 8; ++i)
    word = (word << 8) | digest.bytes[i];
  return word;
}

size_t boundaryIndex(size_t i, size_t j) {
  return (i + Boundaries - j % Boundaries) % Boundaries;
}

template <typename Float> Value sampleFloat(size_t i, size_t position, uint64_t bits) {
  using Limits = std::numeric_limits<Float>;
  using Word = std::conditional_t<sizeof(Float) == 4, uint32_t, uint64_t>;
  static_assert(Limits::is_iec559);
  if (i < Boundaries) {
    constexpr std::array<Float, Boundaries> values{0, 1, -1, Limits::denorm_min(),
                                                   Limits::max()};
    return values[position];
  }
  auto word = static_cast<Word>(bits);
  constexpr auto exponent = std::bit_cast<Word>(Limits::infinity());
  if ((word & exponent) == exponent)
    word ^= Word{1} << (Limits::digits - 1);
  return std::bit_cast<Float>(word);
}

// Each leaf is addressed by its static offset. Changing the active variant
// or sequence length never shifts the stream used for later fields.
Value sample(const Type &type, int64_t seed, size_t i, size_t j) {
  auto bits = [&] { return sampleBits(seed, i, j); };
  auto boundary = i < Boundaries;
  auto position = boundaryIndex(i, j);
  auto flag = [&] { return boundary ? (i + j) % 2 != 0 : (bits() & 1) != 0; };
  auto nested = [&](size_t n) { return sample(type.part(n), seed, i, j + type.offset(n)); };
  switch (type.kind()) {
  case Kind::Mut:
  case Kind::View:
    return sample(type.storage(), seed, i, j);
  case Kind::Range:
    throw Error("type", "ranges are local iteration values");
  case Kind::Text:
    return sample(Type::string(32), seed, i, j);
  case Kind::DynamicVector:
  case Kind::Bytes:
  case Kind::Map:
  case Kind::Set: {
    const auto item = type.element();
    const size_t limit = std::min<size_t>(65, CollectionWords / item.width());
    std::array<size_t, Boundaries> sizes{0, 1, limit / 2, limit - 1, limit};
    auto count = boundary ? sizes[position] : bits() % (limit + 1);
    if (type.kind() == Kind::Bytes) {
      std::string bytes;
      for (size_t n = 0; n < count; ++n)
        bytes.push_back(
            static_cast<char>(sample(Type::U8, seed, i, j + n + 1).unsignedInteger()));
      return type.decodeCollection(bytes);
    }
    Array values;
    std::set<std::vector<int64_t>> keys;
    for (size_t n = 0; n < count; ++n) {
      auto element = sample(item, seed, i, j + 1 + n * item.width());
      if (type.kind() == Kind::Map || type.kind() == Kind::Set) {
        const auto &key = type.kind() == Kind::Map ? element.at("key") : element;
        if (!keys.insert(type.part(0).flatten(key)).second)
          continue;
      }
      values.push_back(std::move(element));
    }
    return values;
  }
  case Kind::Integer: {
    if (!boundary)
      return integer(type, bits());
    auto high = uint64_t{1} << (type.bits() - 1);
    auto ones = mask(type);
    std::array<uint64_t, Boundaries> values{0, 1, ones, high,
                                            type.isSigned() ? high - 1 : ones - 1};
    return integer(type, values[position]);
  }
  case Kind::Float:
    return type.bits() == 32 ? sampleFloat<float>(i, position, boundary ? 0 : bits())
                             : sampleFloat<double>(i, position, boundary ? 0 : bits());
  case Kind::Boolean:
    return flag();
  case Kind::Enum:
    return type.labels()[(boundary ? i + j : bits()) % type.length()];
  case Kind::Array:
  case Kind::Vector:
  case Kind::String: {
    auto count = type.length();
    if (type.sequence()) {
      std::array<size_t, Boundaries> sizes{0, 1, count - 1, count, count / 2};
      count = boundary ? sizes[position] : bits() % (count + 1);
    }
    if (type.kind() == Kind::String) {
      std::vector<int64_t> slots(type.width());
      slots[0] = count;
      constexpr std::array<int64_t, Boundaries> points{0, 0x7f, 0xd7ff, 0xe000, 0x10ffff};
      for (size_t n = 1; n <= count; ++n) {
        if (boundary)
          slots[n] = points[boundaryIndex(i, j + n)];
        else {
          auto point = sampleBits(seed, i, j + n) % (0x110000 - 0x800);
          slots[n] = point < 0xd800 ? point : point + 0x800;
        }
      }
      return type.expand(slots);
    }
    Array result;
    for (size_t n = 0; n < count; ++n)
      result.push_back(nested(n));
    return result;
  }
  case Kind::Record: {
    Object result;
    for (size_t n = 0; n < type.length(); ++n)
      result.emplace(type.labels()[n], nested(n));
    return result;
  }
  case Kind::Variant: {
    size_t offset = j;
    auto build = [&](auto &self, size_t budget) -> Value {
      auto base = offset;
      offset += type.nodeWidth();
      size_t tag = (boundary ? i + base : sampleBits(seed, i, base)) % type.labels().size();
      size_t children = 0;
      for (;; tag = (tag + 1) % type.labels().size()) {
        children = std::ranges::count_if(type.caseFields(tag), &Type::CaseField::self);
        if (children < budget)
          break;
      }
      Object data;
      for (auto &field : type.caseFields(tag))
        data[field.label] = field.self() ? self(self, (budget - 1) / children)
                                         : sample(type.part(field.index), seed, i,
                                                  base + type.offset(field.index));
      return Object{{type.labels()[tag], std::move(data)}};
    };
    return build(build, type.nodeCapacity());
  }
  case Kind::Result: {
    size_t n = flag() ? 0 : 1;
    return Object{{type.labels()[n], nested(n)}};
  }
  }
  throw Error("type", "unknown sampled type");
}

void checkUnicode(int64_t point) {
  if (point < 0 || point > 0x10ffff || (point >= 0xd800 && point < 0xe000))
    throw Error("predicate_unicode", "invalid Unicode scalar in property predicate");
}

Value finite(double number) {
  if (!std::isfinite(number))
    throw Error("predicate_numeric", "nonfinite result in property predicate");
  return number == 0 ? 0.0 : number;
}

Value cast(const Type &from, const Type &to, const Value &value) {
  if (to.kind() == Kind::Float) {
    try {
      // The frame codec rounds directly to the destination precision,
      // including conversions from integers above binary64's exact range.
      return to.expand(to.flatten(value));
    } catch (const Error &) {
      throw Error("predicate_numeric", "out-of-range conversion in property predicate");
    }
  }
  if (from.kind() == Kind::Integer)
    return integer(to, raw(from, value));
  auto truncated = std::trunc(value.real());
  auto limit = std::ldexp(1.0, to.bits() - (to.isSigned() ? 1 : 0));
  if (truncated < (to.isSigned() ? -limit : 0) || truncated >= limit)
    throw Error("predicate_numeric", "out-of-range conversion in property predicate");
  return to.isSigned() ? Value(static_cast<int64_t>(truncated))
                       : Value(static_cast<uint64_t>(truncated));
}

template <typename Number> bool compare(Op op, Number a, Number b) {
  switch (op) {
  case Op::Lt:
    return a < b;
  case Op::Le:
    return a <= b;
  case Op::Gt:
    return a > b;
  case Op::Ge:
    return a >= b;
  default:
    throw Error("predicate", "unknown property operation");
  }
}

template <typename Float> Value floating(Op op, Float a, Float b) {
  switch (op) {
  case Op::Add:
    return finite(a + b);
  case Op::Sub:
    return finite(a - b);
  case Op::Mul:
    return finite(a * b);
  case Op::Div:
    if (b == 0)
      throw Error("predicate_division", "undefined division in property predicate");
    return finite(a / b);
  default:
    return compare(op, a, b);
  }
}

Value numeric(Op op, const Type &type, const Value &left, const Value &right) {
  if (type.kind() == Kind::Float)
    return type.bits() == 32 ? floating<float>(op, left.real(), right.real())
                             : floating<double>(op, left.real(), right.real());
  auto a = raw(type, left), b = raw(type, right);
  auto shift = b & (type.bits() - 1);
  switch (op) {
  case Op::Add:
    return integer(type, a + b);
  case Op::Sub:
    return integer(type, a - b);
  case Op::Mul:
    return integer(type, a * b);
  case Op::BitAnd:
    return integer(type, a & b);
  case Op::BitOr:
    return integer(type, a | b);
  case Op::BitXor:
    return integer(type, a ^ b);
  case Op::Shl:
    return integer(type, a << shift);
  case Op::LShr:
    return integer(type, (a & mask(type)) >> shift);
  case Op::AShr:
    return integer(type, static_cast<uint64_t>(signedValue(type, a) >> shift));
  case Op::Div:
  case Op::Rem: {
    auto minimum = uint64_t{1} << (type.bits() - 1);
    if (!b || (type.isSigned() && (a & mask(type)) == minimum && b == UINT64_MAX))
      throw Error("predicate_division", "undefined division in property predicate");
    if (!type.isSigned())
      return op == Op::Div ? a / b : a % b;
    auto x = left.integer(), y = right.integer();
    return op == Op::Div ? x / y : x % y;
  }
  default:
    return type.isSigned() ? compare(op, left.integer(), right.integer()) : compare(op, a, b);
  }
}

// The dynamic shape has no fixed flattened width. Give a whole tree its
// own stream and reserve disjoint words even for a shorter leaf sample.
// Bound the expansion separately from the graph type depth.
constexpr size_t TreeWords = 65536;
Value sampleTree(const Type &type, int64_t seed, size_t i, size_t &cursor, size_t end) {
  const auto &t = type.storage();
  if (cursor >= end)
    throw Error("limit", "nested sample exceeds 65536 generator words");
  size_t start = cursor++;
  if (!t.nested()) {
    cursor += t.owner() ? CollectionWords : t.width() - 1;
    if (cursor > end)
      throw Error("limit", "nested sample exceeds 65536 generator words");
    return sample(t, seed, i, start);
  }
  if (t.boxed()) {
    Object row;
    for (size_t field = 0; field < t.length(); ++field)
      row.emplace(t.labels()[field], sampleTree(t.part(field), seed, i, cursor, end));
    return row;
  }
  size_t count = (i < Boundaries ? boundaryIndex(i, start) : sampleBits(seed, i, start)) % 3;
  auto element = t.element();
  std::set<std::string> keys;
  Array rows;
  for (size_t n = 0; n < count; ++n) {
    auto item = sampleTree(element, seed, i, cursor, end);
    if (t.kind() == Kind::Map || t.kind() == Kind::Set) {
      auto &k = t.kind() == Kind::Map ? item.at("key") : item;
      auto key = t.part(0).owner() ? t.part(0).encodeCollection(k)
                                   : encode(t.part(0).expand(t.part(0).flatten(k)));
      if (!keys.insert(std::move(key)).second)
        continue;
    }
    rows.push_back(std::move(item));
  }
  return rows;
}

struct Evaluation {
  const Array &args;
  const Value &result;
  std::string_view input, output;
  std::vector<Value> locals{};
  size_t remaining = 65536;

  const Expr *failed = nullptr;
  const std::map<NodeID, Function> *program = nullptr;
  size_t depth = 0;

  // Predicate views refer only to immutable host values. They never share
  // a ticket or a raw address with the execution worker. Encode text and
  // bytes at most once per source, even inside a quantified sample loop.
  std::map<size_t, std::string> buffers{};
  std::map<const Value *, size_t> references{};
  std::vector<const Value *> children{};

  const Value &source(size_t index) const {
    if (index < args.size())
      return args.at(index);
    return index == args.size() ? result : *children.at(index - args.size() - 2);
  }

  Value project(const Type &type, const Value &value) {
    if (!type.collection())
      return value;
    auto [it, added] = references.emplace(&value, args.size() + 2 + children.size());
    if (added)
      children.push_back(&value);
    return reference(type, it->second);
  }

  Value reference(const Type &type, size_t index) {
    const auto &v = source(index);
    if (!type.collection())
      return v;
    auto kind = type.storage().kind();
    if (kind == Kind::Text || kind == Kind::Bytes) {
      auto [it, added] = buffers.try_emplace(index);
      if (added)
        it->second = type.encodeCollection(v);
      return Array{index, 0, it->second.size() / gc_stride(type.storageFormat())};
    }
    return Array{index, 0, type.storage().boxed() ? size_t{1} : v.array().size()};
  }

  Value collection(const Expr &expr) {
    if (expr.op == Op::InputView)
      return Array{args.size() + 1, 0, input.size()};
    Array operands;
    for (const auto &child : expr.inputs)
      operands.push_back(evaluate(child));
    if (expr.op == Op::Range) {
      int64_t lo = operands[0].integer(), hi = operands[1].integer();
      if (lo < 0 || hi < lo)
        throw Error("predicate_bounds", "invalid range in property predicate");
      return Array{0, lo, hi - lo};
    }
    if (expr.op == Op::Borrow)
      return operands.at(0);
    auto &view = operands.at(0).array();
    auto index = view.at(0).unsignedInteger(), base = view.at(1).unsignedInteger(),
         size = view.at(2).unsignedInteger();
    const auto &type = expr.inputs[0].type.storage();
    auto kind = type.kind();
    if (expr.op == Op::Field)
      return project(expr.type, source(index).at(type.labels().at(expr.number)));
    if (expr.op == Op::Length)
      return size;
    if (expr.op == Op::Slice) {
      auto start = static_cast<uint64_t>(operands[1].integer());
      auto count = static_cast<uint64_t>(operands[2].integer());
      if (start > size || count > size - start)
        throw Error("predicate_bounds", "invalid slice in property predicate");
      return Array{index, base + start, count};
    }
    if (expr.op == Op::At) {
      auto offset = static_cast<uint64_t>(operands[1].integer());
      if (offset >= size)
        throw Error("predicate_bounds", "invalid element index in property predicate");
      auto position = base + offset;
      if (kind == Kind::Range)
        return position;
      if (kind == Kind::Bytes || kind == Kind::Text) {
        std::string_view bytes =
            index == args.size() + 1 ? input : std::string_view(buffers.at(index));
        auto stride = gc_stride(type.storageFormat());
        uint64_t scalar = 0;
        for (unsigned char c : bytes.substr(position * stride, stride))
          scalar = scalar * 256 + c;
        return scalar;
      }
      return project(expr.type, source(index).array().at(position));
    }
    if (expr.op == Op::Contains || expr.op == Op::Get || expr.op == Op::GetOr) {
      const Type &keyType = type.part(0);
      bool stringKey = keyType.kind() == Kind::Text;
      std::vector<int64_t> key;
      std::string_view text;
      if (stringKey) {
        const auto &arg = operands.at(1).array();
        text = std::string_view(buffers.at(arg[0].unsignedInteger()))
                   .substr(4 * arg[1].unsignedInteger(), 4 * arg[2].unsignedInteger());
      } else {
        key = keyType.flatten(operands[1]);
      }
      for (const auto &item : source(index).array()) {
        const auto &other = kind == Kind::Set ? item : item.at("key");
        auto cost = stringKey ? 1 + other.string().size() : key.size();
        if (remaining < cost)
          throw Error("predicate_limit", "map lookup exceeded predicate work limit");
        remaining -= cost;
        if (stringKey ? text == keyType.encodeCollection(other)
                      : key == keyType.flatten(other))
          return expr.op == Op::Contains ? Value(true) : project(expr.type, item.at("value"));
      }
      if (expr.op == Op::Contains)
        return false;
      if (expr.op == Op::GetOr)
        return operands[2];
      throw Error("predicate_missing_key", "missing map key in property predicate");
    }
    throw Error("predicate", "invalid collection operation in property predicate");
  }

  Value sequence(const Expr &expr) {
    // Work in code points for strings and in complete element frames for
    // nested vectors. Evaluate every operand before the operation's guards.
    Array operands;
    for (const auto &input : expr.inputs)
      operands.push_back(evaluate(input));
    const auto &type = expr.inputs.front().type;
    if (expr.op == Op::Capacity)
      return type.length();
    auto slots = type.flatten(operands[0]);
    size_t length = type.sequence() ? slots[0] : type.length();
    if (expr.op == Op::Length)
      return length;
    const auto &element = type.part(0);
    auto width = element.width();
    if (expr.op == Op::Slice) {
      auto start = static_cast<uint64_t>(operands[1].integer());
      auto count = static_cast<uint64_t>(operands[2].integer());
      if (start > length || count > length - start)
        throw Error("predicate_bounds", "invalid slice in property predicate");
      std::vector<int64_t> out(type.width());
      out[0] = count;
      std::copy_n(slots.begin() + 1 + width * start, width * count, out.begin() + 1);
      return type.expand(out);
    }
    if (expr.op == Op::Concat) {
      auto right = expr.inputs[1].type.flatten(operands[1]);
      auto count = static_cast<size_t>(right[0]);
      if (count > type.length() - length)
        throw Error("predicate_capacity",
                    "concatenation exceeds capacity in property predicate");
      slots[0] += count;
      std::copy_n(right.begin() + 1, width * count, slots.begin() + 1 + width * length);
      return type.expand(slots);
    }
    bool append = expr.op == Op::Append;
    auto index = append ? length : static_cast<uint64_t>(operands[1].integer());
    if (append) {
      if (length == type.length())
        throw Error("predicate_capacity", "append exceeds capacity in property predicate");
      ++slots[0];
    } else if (index >= length) {
      throw Error("predicate_bounds", "invalid element index in property predicate");
    }
    auto offset = type.offset(index);
    if (expr.op == Op::At)
      return element.expand(std::span(slots).subspan(offset, width));
    if (type.kind() == Kind::String)
      checkUnicode(operands.back().integer());
    auto replacement = element.flatten(operands.back());
    std::copy(replacement.begin(), replacement.end(), slots.begin() + offset);
    return type.expand(slots);
  }

  Value evaluate(const Expr &expr) try {
    struct Frame {
      size_t &depth;
      ~Frame() { --depth; }
    } frame{depth};
    if (++depth > 96)
      throw Error("predicate_limit", "ground expression nesting exceeds 96");
    if (remaining < expr.type.width())
      throw Error("predicate_limit", "property predicate exceeded 65536 scalar slots");
    remaining -= expr.type.width();
    if (expr.memoryOperation())
      return collection(expr);
    auto child = [&](size_t index) { return evaluate(expr.inputs.at(index)); };
    switch (expr.op) {
    case Op::Boolean:
      return expr.number != 0;
    case Op::Integer:
      return expr.number;
    case Op::Result:
      return reference(expr.type, args.size());
    case Op::OutputLength:
      return output.size();
    case Op::InputLength:
      return input.size();
    case Op::OutputByte:
    case Op::Byte: {
      auto index = static_cast<uint64_t>(child(0).integer());
      auto data = expr.op == Op::Byte ? input : output;
      if (index >= data.size())
        throw Error("predicate_bounds", "invalid byte index in property predicate");
      return static_cast<unsigned char>(data[index]);
    }
    case Op::Argument:
      return reference(expr.type, expr.number);
    case Op::Local:
      return locals.at(locals.size() - 1 - expr.number);
    case Op::Constant:
    case Op::Literal: {
      std::vector<int64_t> slots;
      for (const auto &literal : expr.inputs)
        slots.push_back(literal.number);
      return expr.type.expand(slots);
    }
    case Op::Array:
    case Op::Vector: {
      Array values;
      for (auto &item : expr.inputs)
        values.push_back(evaluate(item));
      return values;
    }
    case Op::String: {
      std::vector<int64_t> slots(expr.type.width());
      slots[0] = expr.inputs.size();
      for (size_t i = 0; i < expr.inputs.size(); ++i)
        slots[i + 1] = child(i).integer();
      for (size_t i = 1; i <= expr.inputs.size(); ++i)
        checkUnicode(slots[i]);
      return expr.type.expand(slots);
    }
    case Op::Record: {
      Object fields;
      for (size_t i = 0; i < expr.inputs.size(); ++i)
        fields.emplace(expr.type.labels()[i], child(i));
      return fields;
    }
    case Op::Length:
    case Op::Capacity:
    case Op::Append:
    case Op::Concat:
    case Op::Slice:
    case Op::At:
    case Op::Put:
      return sequence(expr);
    case Op::Cast:
      return cast(expr.inputs[0].type, expr.type, child(0));
    case Op::Field:
    case Op::With: {
      auto fields = child(0).object();
      auto &target = fields.at(expr.inputs[0].type.labels().at(expr.number));
      if (expr.op == Op::Field)
        return target;
      target = child(1);
      return fields;
    }
    case Op::NodeCount:
      return expr.inputs[0].type.flatten(child(0)).at(1);
    case Op::Variant: {
      Object data;
      size_t i = 0;
      for (auto &f : expr.type.caseFields(expr.number))
        data[f.label] = child(i++);
      Object result{{expr.type.labels().at(expr.number), std::move(data)}};
      try {
        expr.type.validate(result);
      } catch (const Error &) {
        throw Error("predicate_capacity", "variant exceeds capacity in property predicate");
      }
      return result;
    }
    case Op::CaseIndex:
    case Op::IsCase:
    case Op::CaseField: {
      auto &type = expr.inputs[0].type;
      auto value = child(0);
      auto tag = type.index(value.object().begin()->first);
      if (expr.op == Op::CaseIndex)
        return static_cast<int64_t>(tag);
      if (expr.op == Op::IsCase)
        return tag == static_cast<size_t>(expr.number);
      if (tag != static_cast<size_t>(expr.number) / MaxSlots)
        throw Error("predicate_variant", "incorrect variant in property predicate");
      auto &field = type.caseFields(tag).at(expr.number % MaxSlots);
      return value.at(type.labels()[tag]).at(field.label);
    }
    case Op::Ok:
    case Op::Error:
      return Object{{expr.op == Op::Ok ? "ok" : "error", child(0)}};
    case Op::IsOk:
      return child(0).find("ok") != nullptr;
    case Op::Unwrap:
    case Op::UnwrapError: {
      auto value = child(0);
      if (auto *payload = value.find(expr.op == Op::Unwrap ? "ok" : "error"))
        return *payload;
      throw Error("predicate_variant", "incorrect result variant in property predicate");
    }
    case Op::Let: {
      auto bound = child(0);
      locals.push_back(std::move(bound));
      auto body = child(1);
      locals.pop_back();
      return body;
    }
    case Op::Fold: {
      auto count = child(0).integer();
      if (count < 0 || count > expr.number)
        throw Error("predicate_bounds", "invalid iteration count in property predicate");
      auto state = child(1);
      for (int64_t i = 0; i < count; ++i) {
        locals.emplace_back(i);
        locals.push_back(std::move(state));
        state = child(2);
        locals.pop_back();
        locals.pop_back();
      }
      return state;
    }
    case Op::Not:
      return !child(0).boolean();
    case Op::If:
      return child(0).boolean() ? child(1) : child(2);
    case Op::Call: {
      if (!program)
        throw Error("predicate", "call not permitted in property predicate");
      Array actuals;
      for (size_t i = 0; i < expr.inputs.size(); ++i)
        actuals.push_back(child(i));
      Evaluation call{actuals, result, {}, {}};
      call.remaining = remaining;
      call.program = program;
      call.depth = depth;
      auto value = call.evaluate(program->at(expr.target).body);
      remaining = call.remaining;
      return value;
    }
    case Op::Assert:
      if (!program)
        throw Error("predicate", "assertion not permitted in property predicate");
      if (!child(0).boolean())
        throw Error("predicate_assertion", "assertion failed");
      return child(1);
    case Op::ProofIndex:
      throw Error("predicate", "invalid operation in property predicate");
    default:
      break;
    }
    // Evaluate both operands before a Boolean operator. Only 'if' is lazy.
    auto left = child(0);
    auto right = child(1);
    const auto &type = expr.inputs[0].type;
    switch (expr.op) {
    case Op::Eq:
    case Op::Ne:
      return (type.flatten(left) == type.flatten(right)) == (expr.op == Op::Eq);
    case Op::And:
      return left.boolean() && right.boolean();
    case Op::Or:
      return left.boolean() || right.boolean();
    default:
      return numeric(expr.op, type, left, right);
    }
  } catch (const Error &) {
    if (!failed)
      failed = &expr;
    throw;
  }
};
} // namespace

std::vector<Array> samples(const Signature &sig, int64_t seed, size_t count) {
  if (!count || count > protocol::MaxCases)
    throw Error("limit", "expected 1..256 test cases");
  std::vector<Array> inputs(count);
  for (size_t i = 0; i < count; ++i) {
    inputs[i].reserve(sig.parameters.size());
    size_t offset = 0;
    for (const auto &type : sig.parameters) {
      if (type.nested()) {
        size_t cursor = offset;
        inputs[i].push_back(sampleTree(type, seed, i, cursor, offset + TreeWords));
        offset += TreeWords;
        continue;
      }
      inputs[i].push_back(sample(type, seed, i, offset));
      // The runtime descriptor width does not include its data. Reserve
      // distinct stream positions for the length and every possible leaf,
      // even when a short sample leaves most of them unused.
      offset += type.collection() ? 1 + CollectionWords : type.width();
    }
  }
  return inputs;
}

Value evaluateGround(const Expr &expr, const Array &args, const Value &result,
                     const std::map<NodeID, Function> &program, size_t &budget) {
  Evaluation evaluation{args, result, {}, {}};
  evaluation.program = &program;
  evaluation.remaining = budget;
  auto value = evaluation.evaluate(expr);
  budget = evaluation.remaining;
  return value;
}

bool evaluateProperty(const Expr &predicate, const Value &source, const Array &args,
                      const Value &result, std::string_view input, std::string_view output) {
  Evaluation evaluation{args, result, input, output};
  try {
    return evaluation.evaluate(predicate).boolean();
  } catch (Error &error) {
    if (evaluation.failed)
      error.location =
          sourceLocation("predicate", source, expressionSite(predicate, *evaluation.failed));
    throw;
  }
}
} // namespace graphc::detail
