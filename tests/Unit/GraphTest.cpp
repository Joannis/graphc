#include "graphc/Graph/Graph.h"
#include <gtest/gtest.h>
#include <limits>

namespace graphc {
namespace {
using enum DependencyKind;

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
  EXPECT_THROW((void)Value(UINT64_MAX), Error);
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
