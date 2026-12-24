#include "graphc/Graph/Graph.h"
#include "graphc/API/JSON.h"
#include <bit>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <random>

namespace graphc {
namespace {
using enum DependencyKind;

TEST(Encoding, NestedValueCopiesPreserveMapsAndArrays) {
  Value nested =
      Object{{"outer", Array{Object{{"inner", Array{Object{{"text", "hello"}}, 7}}}}}};
  Value copy = nested;
  EXPECT_EQ(copy, nested);
  EXPECT_EQ(encode(copy), encode(nested));
  EXPECT_EQ(decode(encode(copy)), nested);
}

TEST(Encoding, GoldenDigest) {
  Value value = Object{{"b", Array{true, Value{}}}, {"a", -2}};
  auto bytes = encode(value);
  // Independently computed from the RFC bytes with the BLAKE3 C library.
  EXPECT_EQ(hash("value", bytes).hex(),
            "8263dfaaa2240fd74d3f555de7696ab0697de7f9abcf122bd5ae967c29e89e56");
  EXPECT_NE(hash("blob", bytes), hash("value", bytes));
  EXPECT_EQ(decode(bytes), value);
  EXPECT_EQ(encode(Object{{"a", -2}, {"b", Array{true, Value{}}}}), bytes);
  for (size_t i = 0; i < bytes.size(); ++i)
    EXPECT_THROW(decode(bytes.substr(0, i)), Error);
  EXPECT_THROW(decode(bytes + "x"), Error);
  bytes[3]++;
  EXPECT_THROW(decode(bytes), Error);
}

TEST(Encoding, BoundsAndMalformedValues) {
  auto value = Array{INT64_MIN, INT64_MAX, true, false, "λ", std::string("a\0b", 3)};
  EXPECT_EQ(decode(encode(value)), Value(value));
  EXPECT_THROW((void)Value(std::numeric_limits<double>::infinity()), Error);
  EXPECT_THROW((void)Value(std::numeric_limits<double>::quiet_NaN()), Error);
  EXPECT_THROW(encode("\xff"), Error);
  Value nested;
  for (int i = 0; i < 130; ++i)
    nested = Array{nested};
  EXPECT_THROW(encode(nested), Error);
  auto bytes = encode(Object{{"a", true}, {"b", false}});
  bytes[bytes.size() - 2] = 'a';
  EXPECT_THROW(decode(bytes), Error);
  bytes = encode(Array{1});
  bytes[5] = '\xff';
  EXPECT_THROW(decode(bytes), Error);
  EXPECT_THROW(Value(1).string(), Error);
}

TEST(Encoding, ExtendedNumbersHaveUniqueCanonicalWords) {
  EXPECT_EQ(encode(uint64_t(INT64_MAX)), encode(INT64_MAX));
  EXPECT_EQ(encode(1.0), std::string("GCV\x02\x07\x3f\xf0\0\0\0\0\0\0", 13));
  EXPECT_EQ(encode(UINT64_MAX), "GCV\x02\x08" + std::string(8, '\xff'));
  EXPECT_EQ(encode(-0.0), encode(0.0));
  EXPECT_NE(encode(0.0), encode(0));
  auto nested = Value(Object{{"numbers", Array{UINT64_MAX, 42, true, 0.125}}});
  auto bytes = encode(nested);
  ASSERT_EQ(bytes[3], 2);
  EXPECT_EQ(decode(bytes), nested);
  for (size_t i = 0; i < bytes.size(); ++i)
    EXPECT_THROW(decode(bytes.substr(0, i)), Error);
  bytes[3] = 1;
  EXPECT_THROW(decode(bytes), Error);
  auto invalidWord = [](char tag, uint64_t bits) {
    auto packet = encode(std::bit_cast<int64_t>(bits));
    packet[3] = 2;
    packet[4] = tag;
    EXPECT_THROW(decode(packet), Error);
  };
  invalidWord(8, INT64_MAX);
  invalidWord(7, 0x7ff0000000000000ULL);
  invalidWord(7, 0xfff8000000000001ULL);
  invalidWord(7, 0x8000000000000000ULL);
  invalidWord(3, 0);
  Value bad;
  bad.data = uint64_t{1};
  EXPECT_THROW(encode(bad), Error);
  bad.data = -0.0;
  EXPECT_THROW(encode(bad), Error);
  EXPECT_THROW(Value(UINT64_MAX).integer(), Error);
  EXPECT_THROW(Value(-1).unsignedInteger(), Error);
  EXPECT_THROW(Value(1.0).integer(), Error);
}

TEST(Encoding, RejectsOverlappingCollectionBudgetsBeforeReadingChildren) {
  // Three slots in the outer array and 999,997 in the first nested array
  // would exceed the one-million-value limit once we count the root too.
  auto nested = [](uint32_t count) {
    std::string bytes = encode(Array{Array{}});
    bytes[8] = 3;
    for (size_t i = 0; i < 4; ++i)
      bytes[10 + i] = static_cast<char>(count >> ((3 - i) * 8));
    bytes.append(count, '\xff');
    return bytes;
  };
  try {
    decode(nested(999997));
    FAIL();
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "encoding");
    EXPECT_STREQ(e.what(), "invalid collection size");
  }
  auto bytes = encode(Object{});
  bytes[8] = 3;
  bytes.append(4, '\0');
  EXPECT_THROW(decode(bytes), Error);
}

TEST(Encoding, DeterministicRoundTripsAndCanonicalMutations) {
  std::mt19937_64 rng(0x6716);
  auto generate = [&](auto &self, int depth) -> Value {
    switch (rng() % (depth ? 8 : 6)) {
    case 0:
      return {};
    case 1:
      return (rng() & 1u) != 0;
    case 2:
      return std::bit_cast<int64_t>(rng());
    case 3:
      return std::string("λ🦉\0\n", 8) + std::to_string(rng());
    case 4:
      return rng();
    case 5: {
      auto x = std::bit_cast<double>(rng());
      return std::isfinite(x) ? x : 0.0;
    }
    case 6: {
      Array a;
      for (int n = rng() % 5; n; --n)
        a.push_back(self(self, depth - 1));
      return a;
    }
    default: {
      Object o;
      for (int n = rng() % 5; n; --n) {
        auto key = std::string("ϕ\0", 3) + std::to_string(rng());
        o.emplace(std::move(key), self(self, depth - 1));
      }
      return o;
    }
    }
  };
  for (int sample = 0; sample < 2000; ++sample) {
    auto value = generate(generate, 5);
    auto canonical = encode(value);
    EXPECT_EQ(decode(canonical), value);
    EXPECT_EQ(parseJSON(json(value)), value);
    auto mutated = canonical;
    mutated[rng() % mutated.size()] ^= static_cast<char>(1u << (rng() % 8));
    Value accepted;
    try {
      accepted = decode(mutated);
    } catch (const Error &e) {
      EXPECT_EQ(e.code, "encoding");
      continue;
    }
    EXPECT_EQ(encode(accepted), mutated);
  }
}

TEST(Identities, UUIDAndDigestRoundTrip) {
  auto id = NodeID::random();
  EXPECT_EQ(NodeID::parse(id.str()), id);
  EXPECT_NE(NodeID::random(), id);
  EXPECT_EQ(id.str()[14], '4');
  EXPECT_EQ(NodeID::named("motor").str()[14], '8');
  EXPECT_EQ(NodeID::named("motor"), NodeID::named("motor"));
  EXPECT_THROW(NodeID::parse("motor"), Error);
  EXPECT_THROW(NodeID::parse(std::string(36, '0')), Error);
  auto digest = hash("unit", "test");
  EXPECT_EQ(Digest::parse(digest.hex()), digest);
  EXPECT_THROW(Digest::parse(std::string(64, 'x')), Error);
}

TEST(Identities, RevisionsSeparateReferencesFacetsAndMetadata) {
  auto a = NodeID::named("a"), b = NodeID::named("b");
  Dependency first{a, ABI}, second{b, Implementation};
  auto payload = Object{{"body", 1}, {"interface", "i64"}, {"contract", "positive"}};
  Node n(a, NodeKind::Function, payload, {first, second, first}, Object{{"name", "old"}});
  Node renamed(b, NodeKind::Function, payload, {second, first}, Object{{"name", "new"}});
  EXPECT_EQ(n.revision, renamed.revision);
  EXPECT_EQ(Node::fromBytes(a, n.canonical(), Object{}).canonical(), n.canonical());
  payload["body"] = 42;
  Node edit(a, NodeKind::Function, payload, {first, second});
  EXPECT_NE(n.revision, edit.revision);
  EXPECT_EQ(n.fingerprint(Contract), edit.fingerprint(Contract));
  EXPECT_EQ(n.fingerprint(ABI), edit.fingerprint(ABI));
  payload["interface"] = "i32";
  Node abi(a, NodeKind::Function, payload, {first, second});
  EXPECT_NE(n.fingerprint(ABI), abi.fingerprint(ABI));
  EXPECT_NE(n.fingerprint(Contract), abi.fingerprint(Contract));
  EXPECT_THROW(nodeKind("bad"), Error);
  EXPECT_THROW(dependencyKind("bad"), Error);
}
} // namespace
} // namespace graphc
