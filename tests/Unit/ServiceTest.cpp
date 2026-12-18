#include "graphc/Runtime/Service.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
// These indices also appear in the independently compiled service host.
// Pin the actual flattened words, including the high bit of an opaque token.
TEST(Service, HostAndGraphAgreeOnFrames) {
  EXPECT_EQ(ServiceFormat, "graphc.service/1");
  auto entry = serviceSignature();
  ASSERT_EQ(entry.parameters.size(), 2u);
  EXPECT_EQ(Signature::fromPayload(entry.description()), entry);
  EXPECT_TRUE(entry.effects.input && entry.effects.output && entry.effects.memory);
  EXPECT_TRUE(entry.capabilities.empty());
  const auto &event = entry.parameters[0];
  Object listener{{"generation", 1}, {"nonce", 75}};
  Object peer{{"generation", 4}, {"nonce", UINT64_MAX}};
  std::vector<std::string> events{"start",    "bound",        "listening", "accepted",
                                  "received", "eof",          "sent",      "closed",
                                  "timeout",  "disconnected", "shutdown"};
  EXPECT_EQ(event.part(event.index("kind")).labels(), events);
  Object received{{"kind", "received"},
                  {"listener", listener},
                  {"peer", peer},
                  {"port", 1234},
                  {"size", 3}};
  EXPECT_EQ(entry.flatten({received, 12}),
            (std::vector<int64_t>{4, 1, 75, 4, -1, 1234, 3, 12}));
  const auto &action = entry.result.part(entry.result.index("action"));
  std::vector<std::string> operations{"bind", "listen", "accept", "receive",
                                      "send", "close",  "stop"};
  EXPECT_EQ(action.part(action.index("kind")).labels(), operations);
  Object send{{"kind", "send"}, {"handle", peer}, {"limit", 0}, {"timeout_ms", 900}};
  EXPECT_EQ(entry.result.flatten(Object{{"state", 13}, {"action", send}}),
            (std::vector<int64_t>{4, -1, 4, 0, 900, 13}));
}

TEST(Service, OnlyInlineValuesOrAnExclusiveCollectionCanPersist) {
  auto full = serviceSignature(Type::array(Type::U64, 57), false);
  EXPECT_EQ(full.inputWidth(), MaxSlots);
  EXPECT_FALSE(full.effects.memory);
  EXPECT_THROW(serviceSignature(Type::array(Type::U64, 58)), Error);
  EXPECT_THROW(serviceSignature(Type::range()), Error);
  EXPECT_THROW(serviceSignature(Type::bytes()), Error);
  EXPECT_THROW(serviceSignature(Type::view(Type::bytes())), Error);
  auto state = Type::mut(Type::map(Type::string(), Type::bytes()));
  EXPECT_THROW(serviceSignature(state, false), Error);
  auto collection = serviceSignature(state);
  EXPECT_EQ(Signature::fromPayload(collection.description()), collection);
  EXPECT_EQ(collection.result, full.result.part(full.result.index("action")));
  EXPECT_EQ(collection.parameters[1], state);
  EXPECT_TRUE(collection.effects.memory);
}
} // namespace
} // namespace graphc::test
