#include "graphc/Graph/Expressions.h"
#include "graphc/Semantics/Function.h"
#include <bit>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>

namespace graphc {
namespace {
using Words = std::vector<int64_t>;
using enum Type::Scalar;

TEST(ValueShapes, SharedOwnedFieldsCannotExpandIntoAnUnboundedDescriptor) {
  auto wide = [](Type item) {
    std::map<std::string, Type> fields;
    for (size_t i = 0; i < MaxSlots; ++i)
      fields.emplace("field" + std::to_string(i), item);
    return Type::record(std::move(fields));
  };
  auto row = wide(wide(Type::string()));
  EXPECT_EQ(row.width(), 1u);
  EXPECT_THROW(wide(row), Error);
}

TEST(ValueShapes, RecursiveVariantsRejectMalformedSpansAndPadding) {
  auto list = Type::variant(
      {{"end", {}}, {"item", {{"head", Type(Bool)}, {"tail", std::nullopt}}}}, 3);
  EXPECT_EQ(Type::parse(list.value()), list);
  EXPECT_EQ(list.width(), 9u);
  Value end = Object{{"end", Object{}}};
  Value item = Object{{"item", Object{{"head", true}, {"tail", end}}}};
  Words words{1, 2, 1, 0, 1, 0, 0, 0, 0};
  EXPECT_EQ(list.flatten(item), words);
  EXPECT_EQ(list.expand(words), item);
  for (size_t i = 0; i < words.size(); ++i) {
    auto corrupt = words;
    corrupt[i] = -1;
    EXPECT_THROW(list.expand(corrupt), Error);
  }
  words[3] = 1;
  EXPECT_THROW(list.expand(words), Error);
  auto transport = Type::vector(list);
  auto items = Array{item, end, item};
  EXPECT_EQ(transport.decodeCollection(transport.encodeCollection(items)), Value(items));
}

TEST(ValueShapes, OnlyTheOriginalScalarPairsUseTheDirectABI) {
  for (Type t : {I8, I16, I32, I64, U8, U16, U32, U64, F32, F64, Bool}) {
    EXPECT_TRUE(t.scalar());
    EXPECT_EQ(t.numeric(), t != Bool);
    EXPECT_EQ(t.width(), 1u);
    EXPECT_EQ(Type::parse(t.value()), t);
    EXPECT_EQ(type(name(t)), t);
    EXPECT_EQ(t.slots(), std::vector<Type::Scalar>{t == Bool ? Bool : I64});
    EXPECT_EQ((Signature{{t}, I64}.framed()), t != I64 && t != Bool);
    EXPECT_EQ((Signature{{Bool}, t}.framed()), t != I64 && t != Bool);
  }
  EXPECT_THROW(type("int"), Error);
  EXPECT_THROW(type("f16"), Error);
  EXPECT_THROW(Type::string(1).bits(), Error);
  EXPECT_TRUE((Signature{{Type::string(1)}, Bool}.framed()));
  EXPECT_TRUE((Signature{{I64}, Type::vector(Bool, 1)}.framed()));
}

TEST(ValueShapes, IntegerSlotsRejectWrongExtensionAndRange) {
  for (Type t : {I8, I16, I32, U8, U16, U32}) {
    int64_t limit = int64_t{1} << (t.bits() - t.isSigned());
    int64_t low = t.isSigned() ? -limit : 0;
    for (auto v : {low, int64_t{0}, limit - 1}) {
      EXPECT_EQ(t.flatten(v), Words{v});
      EXPECT_EQ(t.expand(Words{v}), Value(v));
    }
    for (auto v : {low - 1, limit, INT64_MIN, INT64_MAX}) {
      EXPECT_THROW(t.flatten(v), Error);
      EXPECT_THROW(t.expand(Words{v}), Error);
    }
    EXPECT_THROW(t.flatten(1.0), Error);
    EXPECT_THROW(t.flatten(true), Error);
    EXPECT_THROW(t.flatten(UINT64_MAX), Error);
  }
  EXPECT_EQ(Type(U64).flatten(UINT64_MAX), Words{-1});
  EXPECT_EQ(Type(U64).expand(Words{INT64_MIN}), Value(uint64_t{1} << 63));
  EXPECT_THROW(Type(U64).flatten(-1), Error);
  EXPECT_THROW(Type(I64).flatten(UINT64_MAX), Error);
}

TEST(ValueShapes, FloatingWordsRoundOnceAndCanonicalizeZero) {
  Type f32 = F32, f64 = F64;
  EXPECT_EQ(f32.flatten(1.0 + 0x1p-24), Words{0x3f800000});
  EXPECT_EQ(f32.flatten(1.0 + 0x1.8p-23), Words{0x3f800002});
  EXPECT_EQ(f32.flatten(0x1p-149), Words{1});
  EXPECT_EQ(f32.flatten(-0x1p-150), Words{0});
  EXPECT_EQ(f32.flatten(0x1.fffffefp127), Words{0x7f7fffff});
  EXPECT_THROW(f32.flatten(0x1.ffffffp127), Error);
  EXPECT_THROW(f32.flatten(-0x1p128), Error);
  uint64_t halfway = (uint64_t{1} << 63) + (uint64_t{1} << 39);
  EXPECT_EQ(f32.flatten(halfway), Words{0x5f000000});
  EXPECT_EQ(f32.flatten(halfway + 1), Words{0x5f000001});
  EXPECT_EQ(f32.flatten(static_cast<double>(halfway + 1)), Words{0x5f000000});
  EXPECT_EQ(f64.flatten(0x1p-1074), Words{1});
  EXPECT_EQ(f64.flatten(-0.0), Words{0});
  EXPECT_EQ(f64.expand(f64.flatten(UINT64_MAX)), Value(0x1p64));
  for (auto word : Words{-1, 0x100000000, 0x7f800000, 0xff800000, 0x7f800001, 0x80000000})
    EXPECT_THROW(f32.expand(Words{word}), Error);
  for (auto word : Words{INT64_MIN, -1, 0x7ff0000000000000, 0x7ff8000000000001})
    EXPECT_THROW(f64.expand(Words{word}), Error);
}

TEST(ValueShapes, StringsUseUnicodeScalarsIncludingNullAndNoncharacters) {
  auto t = Type::string(6);
  auto text = std::string("a\0", 2) + "🙂é\xf4\x8f\xbf\xbf";
  Words words{6, 'a', 0, 0x1f642, 'e', 0x301, 0x10ffff};
  EXPECT_EQ(t.flatten(text), words);
  EXPECT_EQ(t.expand(words), Value(text));
  EXPECT_NE(t.flatten("é"), t.flatten("é"));
  EXPECT_EQ(t.flatten(""), Words(7));
  EXPECT_THROW(t.flatten(text + "!"), Error);
  for (auto bad : {"\xc0\x80", "\xf4\x90\x80\x80", "\xed\xa0\x80", "\xe0\xa0", "\xff"})
    EXPECT_THROW(t.flatten(bad), Error);
  for (auto bad : {-1, 0xd800, 0xdfff, 0x110000}) {
    words[1] = bad;
    EXPECT_THROW(t.expand(words), Error);
  }
  EXPECT_THROW(t.expand(Words{0, 0, 0, 0, 0, 0, 1}), Error);
  EXPECT_THROW(t.expand(Words{-1, 0, 0, 0, 0, 0, 0}), Error);
  EXPECT_THROW(t.expand(Words{7, 0, 0, 0, 0, 0, 0}), Error);
}

TEST(ValueShapes, RuntimeStringsStreamScalarChunksAcrossEncodingBoundaries) {
  auto type = Type::string();
  for (size_t count : {255, 256, 257, 511, 512, 513, 131071}) {
    auto text = std::string(count, 'a') + "🙂é\xf4\x8f\xbf\xbf";
    text.push_back('\0');
    auto transfer = type.encodeCollection(text);
    EXPECT_EQ(transfer.size(), (count + 5) * 4);
    EXPECT_EQ(type.decodeCollection(transfer), Value(text));
    EXPECT_THROW(type.encodeCollection(text + "\xed\xa0\x80"), Error);
    EXPECT_THROW(type.encodeCollection(text + "\xf4\x8f"), Error);
    EXPECT_THROW(type.decodeCollection(std::string_view(transfer).substr(1)), Error);
  }
  EXPECT_THROW(type.encodeCollection(std::string(MaxCollectionBytes / 4 + 1, 'x')), Error);
}

TEST(ValueShapes, NestedSequencesAreFixedFootprintWithZeroInactiveWords) {
  auto element =
      Type::result(Type::string(2), Type::record({{"count", U8}, {"valid", Bool}}));
  auto t = Type::vector(element, 2);
  EXPECT_EQ(t.width(), 13u);
  EXPECT_EQ(t.offset(0), 1u);
  EXPECT_EQ(t.offset(1), 7u);
  EXPECT_EQ(t.part(1), element);
  EXPECT_EQ(t.slots(), (std::vector<Type::Scalar>{I64, Bool, I64, I64, I64, I64, Bool, Bool,
                                                  I64, I64, I64, I64, Bool}));
  EXPECT_EQ(t.value().at("capacity").integer(), 2);
  EXPECT_EQ(Type::parse(t.value()), t);
  Value ok = Object{{"ok", "ß"}};
  Value error = Object{{"error", Object{{"count", 255}, {"valid", true}}}};
  EXPECT_EQ(t.flatten(Array{}), Words(t.width(), 0));
  EXPECT_EQ(t.flatten(Array{ok, error}), (Words{2, 1, 1, 0xdf, 0, 0, 0, 0, 0, 0, 0, 255, 1}));
  auto active = t.flatten(Array{ok});
  EXPECT_EQ(t.expand(active), Value(Array{ok}));
  for (size_t i = 4; i < active.size(); ++i) {
    auto bad = active;
    bad[i] = 1;
    EXPECT_THROW(t.expand(bad), Error);
  }
  active[0] = 3;
  EXPECT_THROW(t.expand(active), Error);
  EXPECT_THROW(t.flatten(Array{ok, error, ok}), Error);
  EXPECT_THROW(t.flatten(Array{Object{{"ok", "too"}}}), Error);
}

TEST(ValueShapes, CapacityAndDepthAreCheckedBeforeExpansion) {
  EXPECT_EQ(Type::vector(U16, 63).width(), MaxSlots);
  EXPECT_EQ(Type::string(63).width(), MaxSlots);
  EXPECT_THROW(Type::vector(U16, SIZE_MAX), Error);
  EXPECT_THROW(Type::vector(Type::string(2), 22), Error);
  EXPECT_THROW(Type::string(SIZE_MAX), Error);
  EXPECT_THROW(Type::vector(U16, 0), Error);
  for (auto &v : Array{Object{{"string", -1}}, Object{{"string", 64}}, Object{{"string", 0}},
                       Object{{"string", 1.0}}, Object{{"vector", Object{{"view", "bytes"}}}},
                       Object{{"vector", "u8"}, {"capacity", UINT64_MAX}},
                       Object{{"vector", "bool"}, {"capacity", 1}, {"length", 1}}})
    EXPECT_THROW(Type::parse(v), Error);
  EXPECT_EQ(Type::parse(Object{{"vector", "i64"}}), Type::vector(I64));
  auto nested = Type::string(1);
  while (nested.depth() < MaxTypeDepth)
    nested = Type::vector(nested, 1);
  EXPECT_EQ(Type::parse(nested.value()), nested);
  EXPECT_THROW(Type::vector(nested, 1), Error);
}

TEST(ValueShapes, ConstructorAttributesAndLiteralDataDoNotBecomeExpressions) {
  auto layout = NodeID::named("element");
  auto fn = NodeID::named("construct");
  auto ref = typeRef(layout);
  auto vector = Type::vector(U8, 2);
  auto n =
      makeFunction(fn, {{}, vector},
                   Array{"vector", ref, 2, Array{"cast", ref, 42}, Array{"literal", ref, 5}});
  EXPECT_EQ(n.dependencies, (std::vector<Dependency>{{layout, DependencyKind::Layout}}));
  auto paths = expressionIDs(n);
  EXPECT_EQ(paths.size(), 4u);
  for (auto key : {"", "/3", "/3/2", "/4"})
    EXPECT_TRUE(paths.contains(key));
  auto s = makeFunction(fn, {{}, Type::string(5)}, Array{"string", 5, 65, 66});
  EXPECT_EQ(expressionIDs(s).size(), 3u);
  EXPECT_TRUE(expressionIDs(s).contains("/2"));
  auto data = makeFunction(fn, {{}, Type::string(5)},
                           Array{"literal", Object{{"string", 5}}, "$ref"});
  EXPECT_EQ(expressionIDs(data).size(), 1u);
  EXPECT_TRUE(data.dependencies.empty());
}
TEST(ValueShapes, EightByteCollectionRoundTripPreservesWordOrder) {
  // Exercises the 8-byte fast-path in read() via encodeCollection/decodeCollection.
  // A U64 vector produces 8-byte words that hit the memcpy+bswap64 path.
  auto u64vec = Type::vector(Type::U64, 4);
  Array items{Array{int64_t{0x0102030405060708ULL}},
              Array{int64_t{0xAABBCCDDEEFF0011ULL}},
              Array{int64_t{0x00000000FFFFFFFFULL}},
              Array{int64_t{0xFFFFFFFF00000000ULL}}};
  auto encoded = u64vec.encodeCollection(items);
  // Each U64 element is 8 bytes; 4 elements = 32 bytes total.
  EXPECT_EQ(encoded.size(), 32u);
  auto decoded = u64vec.decodeCollection(encoded);
  EXPECT_EQ(decoded, Value(items));

  // Single-element edge case (exactly one 8-byte word).
  auto single = Type::vector(Type::U64, 1);
  Array one{Array{int64_t{0xDEADBEEFCAFEBABEULL}}};
  auto enc1 = single.encodeCollection(one);
  EXPECT_EQ(enc1.size(), 8u);
  EXPECT_EQ(single.decodeCollection(enc1), Value(one));
}

} // namespace
} // namespace graphc
