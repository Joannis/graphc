#include "../../lib/Runtime/Reply.h"
#include "../../lib/Runtime/Stream.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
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
  MemoryReply memory{56, &type, {}, {{56, 1}}};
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

TEST(WorkerReply, NestedAllocationCountsIncludeAllImportedAndReturnedChildren) {
  auto type = Type::vector(Type::string());
  CollectionUsage charge;
  Value values = Array{"x", "y"};
  auto bytes = type.encodeCollection(values, &charge);
  EXPECT_EQ(charge.allocations, 3u);
  auto packet = [&](uint64_t allocations) {
    auto output = prefix + std::string("\0\0\1", 3);
    for (uint64_t word : std::array<uint64_t, 4>{0, charge.bytes, allocations, bytes.size()})
      for (int i = 56; i >= 0; i -= 8)
        output.push_back(static_cast<char>(word >> i));
    return output + bytes;
  };
  MemoryReply memory{charge.bytes, &type, {}};
  auto read = [&](uint64_t n) {
    return parseReply(packet(n), "stamp", 1, 1, nullptr, &memory);
  };
  EXPECT_THROW(read(2), Error);
  EXPECT_TRUE(memory.reports.empty());
  EXPECT_EQ(read(3), Array{values});
  memory.imported = {{charge.bytes, 4}};
  EXPECT_THROW(read(3), Error);
  EXPECT_EQ(read(4), Array{values});
}

std::string streamPacket(StreamPhase phase, size_t index, std::string_view bytes = {}) {
  auto packet = std::string(StreamMagic) +
                Runner{GRAPHC_RUNNER}.identity().at("implementation").string();
  packet.push_back(static_cast<char>(phase));
  for (uint64_t word : {index, bytes.size()})
    for (int i = 56; i >= 0; i -= 8)
      packet.push_back(static_cast<char>(word >> i));
  packet += bytes;
  return packet;
}

TEST(StreamExchange, ChecksPartialPagesAndOnlyPublishesAfterEofAndCompletion) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  std::string_view input = "a\nbcd\n";
  auto reader = [&](std::span<char> target, auto) -> size_t {
    if (input.empty())
      return 0;
    target.front() = input.front();
    input.remove_prefix(1);
    return 1;
  };
  detail::StreamExchange stream(reader, {.chunkBytes = 4, .lines = true});
  auto accept = [&](std::string_view s) { return stream.accept(s, deadline); };
  auto pull = streamPacket(Pull, 0);
  EXPECT_THROW(accept("invalid"), Error);
  EXPECT_THROW(accept(streamPacket(Drain, 0)), Error);
  EXPECT_THROW(accept(streamPacket(Pull, 1)), Error);
  EXPECT_THROW(accept(streamPacket(Pull, 0, "unexpected")), Error);
  auto forged = pull;
  forged[StreamMagic.size()] ^= 1;
  EXPECT_THROW(accept(forged), Error);
  auto first = accept(pull);
  ASSERT_TRUE(first);
  EXPECT_EQ(first->substr(PageMagic.size() + 8), "a\n");
  auto second = streamPacket(Pull, 1, "one");
  for (size_t i = StreamMagic.size(); i < second.size(); ++i)
    EXPECT_FALSE(accept(std::string_view(second).substr(0, i)));
  EXPECT_THROW(accept(second + "extra"), Error);
  auto page = accept(second);
  ASSERT_TRUE(page);
  EXPECT_EQ(page->substr(PageMagic.size() + 8), "bcd\n");
  EXPECT_THROW(accept(streamPacket(Complete, 0)), Error);
  EXPECT_TRUE(accept(streamPacket(Pull, 2, "two")));
  EXPECT_THROW(accept(streamPacket(Pull, 3)), Error);
  EXPECT_TRUE(accept(streamPacket(Drain, 0, "-")));
  EXPECT_THROW(stream.finish({}), Error);
  EXPECT_THROW(accept(streamPacket(Complete, 0)), Error);
  EXPECT_TRUE(accept(streamPacket(Complete, 1, "done")));
  EXPECT_THROW(accept(streamPacket(Complete, 2)), Error);
  auto result = stream.finish({});
  EXPECT_EQ(result.inputDigest, hash("input-bytes", "a\nbcd\n"));
  EXPECT_EQ(result.outputDigest, hash("output-bytes", "onetwo-done"));
  EXPECT_EQ(result.page(2, 4).at("data"), "etwo");
  EXPECT_EQ(result.page(2, 4).at("next"), 6);
  EXPECT_THROW(result.page(12), Error);
  EXPECT_THROW(result.page(0, 0), Error);
  EXPECT_EQ(result.chunks, 2u);
  EXPECT_EQ(result.drains, 2u);
}

TEST(StreamExchange, LimitsReadAheadEvenWhenTheWindowIsMuchLargerThanTheInputBudget) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  std::string_view input = "a\nbc and more";
  auto reader = [&](std::span<char> target, auto) {
    auto n = input.copy(target.data(), target.size());
    input.remove_prefix(n);
    return n;
  };
  detail::StreamExchange limited(reader, {.inputLimit = 3});
  EXPECT_THROW(limited.accept(streamPacket(Pull, 0), deadline), Error);
  EXPECT_EQ(input, " and more");

  input = "a\nbc";
  detail::StreamExchange exact(reader, {.chunkBytes = 3, .lines = true, .inputLimit = 4});
  auto pull = [&](size_t i) {
    return exact.accept(streamPacket(Pull, i), deadline).value().substr(PageMagic.size() + 8);
  };
  EXPECT_EQ(pull(0), "a\n");
  EXPECT_EQ(pull(1), "bc");
  EXPECT_EQ(pull(2), "");
  ASSERT_TRUE(exact.accept(streamPacket(Complete, 0), deadline));
  EXPECT_EQ(exact.finish({}).inputBytes, 4u);

  // Also validate the reader's result on the final one-byte EOF probe.
  auto bad = [](std::span<char> target, auto) {
    if (target.size() > 1)
      std::fill(target.begin(), target.end(), 'x');
    return size_t{2};
  };
  detail::StreamExchange invalid(bad, {.chunkBytes = 2, .lines = true});
  try {
    (void)invalid.accept(streamPacket(Pull, 0), deadline);
    FAIL() << "expected an invalid read length";
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "input");
  }
}

TEST(StreamExchange, RejectsInvalidReaderLengthsDeadlinesAndOutputOutsideBudget) {
  auto bad = [](std::span<char> target, auto) { return target.size() + 1; };
  detail::StreamExchange reader(bad, {.chunkBytes = 16});
  auto later = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  EXPECT_THROW(reader.accept(streamPacket(Pull, 0), later), Error);
  EXPECT_THROW(reader.accept(streamPacket(Pull, 0), detail::Deadline{}), Error);
  detail::StreamExchange stream([](auto, auto) { return 0; },
                                {.chunkBytes = 1, .outputLimit = 1});
  ASSERT_TRUE(stream.accept(streamPacket(Pull, 0), later));
  EXPECT_TRUE(stream.accept(streamPacket(Drain, 0, "a"), later));
  EXPECT_THROW(stream.accept(streamPacket(Complete, 1, "b"), later), Error);
  EXPECT_THROW(stream.finish({}), Error);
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

TEST(WorkerReply, GridRowsHaveDistinctFramingAndBounds) {
  auto header = std::string(GridMagic) + "stamp";
  auto parseGrid = [](std::string_view bytes, size_t count) {
    return parseReply(bytes, "stamp", count, 1, nullptr, nullptr, nullptr, true);
  };
  auto ok = header + std::string("\x00\x01\x00\x01", 4) + std::string(257 * 8, '\0');
  EXPECT_EQ(parseGrid(ok, 257).size(), 257u);
  EXPECT_THROW(parseGrid(ok, 1), Error);
  EXPECT_THROW(parseGrid(ok, MaxGrid + 1), Error);
  EXPECT_THROW(parseGrid(ok + "x", 257), Error);
  EXPECT_THROW(parseGrid(prefix + std::string("\x00\x00\x01", 3) + std::string(8, '\0'), 1),
               Error);
  EXPECT_THROW(parse(header + std::string("\x00\x00\x01", 3) + std::string(8, '\0'), 1),
               Error);
  EXPECT_THROW(parseReply(ok, "stamp", 257, 2, nullptr, nullptr, nullptr, true), Error);
  auto fault = header + std::string("\x01\x01\x00", 3) + std::string(18, '\0');
  for (size_t n = header.size(); n < fault.size(); ++n)
    EXPECT_THROW(parseGrid(std::string_view(fault).substr(0, n), 257), Error);
  try {
    parseGrid(fault, 257);
    FAIL();
  } catch (const GuardFailure &guard) {
    EXPECT_EQ(guard.index, 256u);
  }
  try {
    parseGrid(fault, 256);
    FAIL();
  } catch (const Error &error) {
    EXPECT_EQ(error.code, "worker");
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
