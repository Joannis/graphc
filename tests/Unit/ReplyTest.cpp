#include "../../lib/Runtime/Reply.h"
#include "graphc/Runtime/Protocol.h"
#include <gtest/gtest.h>

namespace graphc::protocol {
namespace {
const std::string prefix = std::string(ReplyMagic) + "stamp";
Array parse(std::string_view packet, size_t count = 2, size_t width = 1) {
  return parseReply(packet, "stamp", count, width);
}

TEST(WorkerReply, CollectionPacketsContainOnlyCanonicalElementsAndCredibleUsage) {
  auto word = [](uint64_t n) {
    std::string bytes;
    for (int i = 56; i >= 0; i -= 8)
      bytes.push_back(static_cast<char>(n >> i));
    return bytes;
  };
  auto header = prefix + std::string("\0\0\1", 3);
  auto packet = header + word(0) + word(56) + word(1) + word(8) + word(1);
  auto type = Type::vector(Type::Bool);
  MemoryReply memory{56, &type, {}, {56}, 1};
  auto read = [&](std::string_view input) {
    return parseReply(input, "stamp", 1, 1, nullptr, &memory);
  };
  EXPECT_EQ(read(packet), (Array{Array{true}}));
  ASSERT_EQ(memory.reports.size(), 1u);
  EXPECT_EQ(memory.reports[0].peak, 56u);
  memory.reports.clear();
  for (size_t n = 0; n < packet.size(); ++n)
    EXPECT_THROW(read(std::string_view(packet).substr(0, n)), Error);
  for (auto [index, value] :
       {std::pair{0, 1}, {1, 0}, {1, 55}, {1, 57}, {2, 0}, {3, 7}, {3, 9}, {4, 2}}) {
    auto forged = packet;
    forged.replace(header.size() + index * 8, 8, word(value));
    EXPECT_THROW(read(forged), Error);
  }
  EXPECT_THROW(read(packet + "!"), Error);
  EXPECT_THROW(read(header + word(0) + word(56) + word(1) + word(UINT64_MAX)), Error);
  auto keys = Type::set(Type::I64);
  memory = {80, &keys, {}};
  EXPECT_THROW(read(header + word(0) + word(80) + word(1) + word(16) + word(1) + word(1)),
               Error);
  EXPECT_THROW(read(header + word(0) + word(56) + word(1) + word(8) + word(1)), Error);
  EXPECT_TRUE(memory.reports.empty());
  EXPECT_THROW(parse(packet, 1), Error);
}

TEST(WorkerReply, ParentChecksMagicStampShapeBoundsAndEveryTruncation) {
  auto packet = prefix + std::string("\x00\x01\x01", 3) + std::string(8, '\xff') +
                std::string("\x80", 1) + std::string(7, '\0');
  EXPECT_EQ(parse(packet), (Array{Array{-1}, Array{INT64_MIN}}));
  for (size_t i = 0; i < packet.size(); ++i)
    EXPECT_THROW(parse(std::string_view(packet).substr(0, i)), Error);
  EXPECT_THROW(parse(packet + "!"), Error);
  EXPECT_THROW(parse(packet, 1, 2), Error);
  EXPECT_THROW(parse(packet, 0), Error);
  EXPECT_THROW(parse(packet, MaxCases + 1), Error);
  EXPECT_THROW(parse(packet, 2, 0), Error);
  EXPECT_THROW(parse(packet, 2, MaxSlots + 1), Error);
  EXPECT_THROW(parseReply(packet, "other", 2, 1), Error);
  packet[0] = 'D';
  EXPECT_THROW(parse(packet), Error);
  EXPECT_THROW(parse(std::string(MaxResponse + 1, 0)), Error);
  // A v4 result or any canonical pre-link diagnostic must never become values.
  EXPECT_THROW(parse(encode(Object{{"worker", "stamp"}, {"values", Array{Array{42}}}}), 1),
               Error);
  const auto failure = encode(Object{{"worker", "stamp"},
                                     {"error", "isolation"},
                                     {"message", "filter unavailable"},
                                     {"node", ""}});
  try {
    parse(failure);
    FAIL();
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "isolation");
  }
}

TEST(WorkerReply, GuardOriginAndIndexAreBoundedAndDisjointFromValues) {
  const auto id = NodeID::named("worker-guard");
  auto packet = prefix + std::string("\x04\xff", 2) +
                std::string(id.bytes.begin(), id.bytes.end()) + std::string("\x10\x00", 2);
  try {
    parse(packet, 256);
    FAIL();
  } catch (const GuardFailure &e) {
    EXPECT_EQ(e.index, 255u);
    EXPECT_EQ(e.site, MaxExpressionOperations);
    EXPECT_EQ(e.node, id.str());
    EXPECT_EQ(e.code, "bounds");
  }
  for (auto bad : {packet + "x", packet.substr(0, packet.size() - 1), packet}) {
    try {
      parse(bad, 255);
      FAIL();
    } catch (const Error &e) {
      EXPECT_EQ(e.code, "worker");
    }
  }
  for (size_t i = 0; i < packet.size(); ++i)
    EXPECT_THROW(parse(std::string_view(packet).substr(0, i), 256), Error);
  packet.back() = 1;
  EXPECT_THROW(parse(packet, 256), Error);
  packet.back() = 0;
  packet[prefix.size()] = 3;
  EXPECT_THROW(parse(packet, 256), Error);
  packet[prefix.size()] = 6;
  EXPECT_THROW(parse(packet, 256), Error);
}

TEST(WorkerReply, ValueGuardsAreValidWithoutAnOutputCapability) {
  const auto id = NodeID::named("value-guard");
  auto packet = prefix + std::string("\x00\x01", 2) +
                std::string(id.bytes.begin(), id.bytes.end()) + std::string("\x00\x01", 2);
  for (auto [code, reason] : {std::pair{8, "capacity"}, {9, "unicode"}, {10, "numeric"}}) {
    packet[prefix.size()] = static_cast<char>(code);
    try {
      parse(packet);
      FAIL() << "expected " << reason;
    } catch (const GuardFailure &failure) {
      EXPECT_EQ(failure.code, reason);
      EXPECT_EQ(failure.node, id.str());
      EXPECT_EQ(failure.index, 1u);
      EXPECT_EQ(failure.site, 1u);
    }
  }
  for (auto invalid : {6, 7, 11, 255}) {
    packet[prefix.size()] = static_cast<char>(invalid);
    try {
      parse(packet);
      FAIL();
    } catch (const Error &error) {
      EXPECT_EQ(error.code, "worker");
    }
  }
}
TEST(WorkerReply, CapturedOutputIsBoundedAndPublishedOnlyWithACompleteReply) {
  auto word = [](char byte) { return std::string(7, '\0') + byte; };
  auto header = prefix + std::string("\x00\x01\x01", 3);
  auto data = std::string("\0\xffZ", 3);
  auto packet = header + word(1) + word(3) + data + word(2) + word(0);
  std::vector<std::string> bytes{"previous"};
  auto capture = [&](std::string_view reply) {
    return parseReply(reply, "stamp", 2, 1, &bytes);
  };
  for (size_t n = 0; n < packet.size(); ++n)
    EXPECT_THROW(capture(std::string_view(packet).substr(0, n)), Error);
  EXPECT_THROW(capture(packet + "x"), Error);
  EXPECT_THROW(capture(header + word(1) + std::string(8, '\xff') + word(2) + word(0)), Error);
  EXPECT_THROW(parse(packet), Error);
  auto tooMuch = prefix + static_cast<char>(BatchOutputLimit);
  EXPECT_THROW(parse(tooMuch), Error);
  EXPECT_THROW(capture(tooMuch + "x"), Error);
  try {
    capture(tooMuch);
    FAIL();
  } catch (const Error &error) {
    EXPECT_EQ(error.code, "limit");
  }
  EXPECT_EQ(bytes, std::vector<std::string>{"previous"});
  EXPECT_EQ(capture(packet), (Array{Array{1}, Array{2}}));
  EXPECT_EQ(bytes, (std::vector<std::string>{data, ""}));
}
} // namespace
} // namespace graphc::protocol
