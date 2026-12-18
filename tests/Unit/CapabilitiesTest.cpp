#include "../../lib/Runtime/Broker.h"
#include "graphc/API/JSON.h"
#include "graphc/Runtime/Protocol.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
using namespace protocol;
const CallInterface sig{{Type::Bool}, Type::I64};
const Capabilities caps{{"device.read", sig}};
const auto subject = NodeID::named("worker-calls");
const auto version = Runner{GRAPHC_RUNNER}.identity().at("implementation").string();

Object grant() {
  return Object{{"interface", sig.value()},
                {"command", Array{"/opt/device", "--input"}},
                {"max_calls", 5},
                {"timeout_ms", 50}};
}
Value replay(Array rows) {
  return Object{{"format", ReplayFormat},
                {"capabilities", capabilityTable(caps)},
                {"calls", std::move(rows)}};
}
Value row() {
  return Object{{"name", "device.read"}, {"case", 0}, {"args", Array{true}}, {"result", -3}};
}
std::string packet() {
  auto key = capabilityKey("device.read", sig);
  std::string data = std::string(CallMagic) + version;
  data += '\0';
  data.append(subject.bytes.begin(), subject.bytes.end());
  data.append("\x00\x01", 2);
  data.append(key.bytes.begin(), key.bytes.end());
  data.append("\x01\x01", 2);
  data.append(4, '\0');
  data.append(7, '\0');
  data += '\1';
  return data;
}

TEST(Capabilities, ClosedGrantSchemaAndPrivateLaunchConfiguration) {
  auto parse = [](Object entry, std::string name = "device.read") {
    return CapabilityGrants::parse(Object{{"format", CapabilityGrants::Format},
                                          {"grants", Object{{name, std::move(entry)}}}});
  };
  auto indirect = grant();
  indirect["interface"] = CallInterface{{Type::bytes()}, Type::I64}.value();
  EXPECT_THROW(parse(indirect), Error);
  auto grants = parse(grant());
  EXPECT_EQ(grants.require("device.read", sig).maxCalls, 5u);
  EXPECT_THROW(grants.require("other", sig), Error);
  EXPECT_THROW(grants.require("device.read", CallInterface{{Type::I64}, Type::I64}), Error);
  auto info = json(grants.describe());
  EXPECT_EQ(info.find("/opt/device"), std::string::npos);
  EXPECT_EQ(info.find("--input"), std::string::npos);
  EXPECT_TRUE(validCapability("a2.b_3.C"));
  for (std::string name :
       {"", ".a", "a.", "a..b", "foo..", "_x", "2x", "a/b", "foo:bar", "a.b x", "ä"})
    EXPECT_THROW(parse(grant(), name), Error);
  EXPECT_FALSE(validCapability(std::string(64, 'x')));
  EXPECT_TRUE(validCapability(std::string(63, 'x') + "." + std::string(63, 'y')));
  EXPECT_FALSE(validCapability(std::string(63, 'x') + ".a." + std::string(62, 'y')));
  for (auto &[key, value] : std::vector<std::pair<std::string, Value>>{
           {"command", Array{}},
           {"command", Array{"device"}},
           {"command", Array{"/path", 1}},
           {"command", Array{std::string("/a\0b", 4)}},
           {"command", Array(33, "/path")},
           {"command", Array{"/path", std::string(4097, 'a')}},
           {"max_calls", -1},
           {"max_calls", 0},
           {"max_calls", 257},
           {"timeout_ms", 0},
           {"timeout_ms", 60001},
           {"interface", Object{}},
           {"env", Object{}}}) {
    auto entry = grant();
    entry[key] = value;
    EXPECT_THROW(parse(entry), Error) << key;
  }
}

TEST(Capabilities, ReplayValidatesCompleteTypesCasesAndBounds) {
  auto input = replay({row()});
  validateReplay(input, caps, 1);
  EXPECT_THROW(validateReplay(input, {}, 1), Error);
  EXPECT_THROW(
      validateReplay(input, (Capabilities{{"device.read", {{Type::Bool}, Type::U64}}}), 1),
      Error);
  EXPECT_THROW(validateReplay(input, caps, 0), Error);
  auto later = row().object();
  later["case"] = 1;
  validateReplay(replay({row(), later}), caps, 2);
  EXPECT_THROW(validateReplay(replay({later, row()}), caps, 2), Error);
  EXPECT_THROW(validateReplay(replay(Array(MaxCalls + 1, row())), caps, 1), Error);
  for (auto &[key, value] : Object{{"name", "other"},
                                   {"args", Array{1}},
                                   {"case", -1},
                                   {"result", true},
                                   {"extra", true}}) {
    auto entry = row().object();
    entry[key] = value;
    EXPECT_THROW(validateReplay(replay({entry}), caps, 1), Error) << key;
  }
  auto entries = replay({}).object();
  entries["calls"] = Array{std::string(MaxReplayBytes, 'x')};
  EXPECT_THROW(validateReplay(entries, caps, 1), Error);
  entries["calls"] = Array{};
  entries["format"] = "graphc.replay/0";
  EXPECT_THROW(validateReplay(entries, caps, 1), Error);
}

TEST(WorkerReply, ExternalFrameChecksEveryTruncationStampWidthsAndCase) {
  auto data = packet();
  auto call = parseCall(data, version, 1);
  ASSERT_TRUE(call);
  EXPECT_EQ(call->key, capabilityKey("device.read", sig));
  EXPECT_EQ(call->origin, subject);
  EXPECT_EQ(call->inputs, std::vector<int64_t>({1}));
  EXPECT_EQ(call->site, 1u);
  EXPECT_EQ(call->index, 0u);
  EXPECT_EQ(call->width, 1u);
  for (size_t n = CallMagic.size(); n < data.size(); ++n)
    EXPECT_FALSE(parseCall(data.substr(0, n), version, 1));
  EXPECT_THROW(parseCall(data + "!", version, 1), Error);
  EXPECT_THROW(parseCall(data, "other", 1), Error);
  EXPECT_THROW(parseCall(data, version, 0), Error);
  EXPECT_THROW(parseCall(data, version, MaxCases + 1), Error);
  EXPECT_THROW(parseCall("bad", version, 1), Error);
  for (auto [index, value] :
       {std::pair{0, 1}, {18, 0}, {17, 17}, {51, 65}, {52, 65}, {52, 0}}) {
    auto bad = data;
    bad[CallMagic.size() + version.size() + index] = static_cast<char>(value);
    EXPECT_THROW(parseCall(bad, version, 1), Error);
  }
  EXPECT_THROW(resultPacket({}), Error);
  EXPECT_THROW(resultPacket(std::vector<int64_t>(MaxSlots + 1)), Error);
  auto response = resultPacket(std::vector<int64_t>{-3, INT64_MIN});
  EXPECT_EQ(response, std::string(ResultMagic) + std::string("\2", 1) +
                          std::string(7, '\xff') + "\xfd\x80" + std::string(7, '\0'));
}

TEST(WorkerReply, BufferedFrameRejectsTruncationSurplusAndForgedDescriptors) {
  const CallInterface echo{
      {Type::view(Type::string())}, Type::string(), CallInterface::Buffers{{8}, 8}};
  Capabilities endpoints{{"value.echo", echo}};
  Value tape = Object{
      {"format", BufferedReplayFormat},
      {"capabilities", capabilityTable(endpoints)},
      {"calls",
       Array{Object{
           {"case", 0}, {"name", "value.echo"}, {"args", Array{"π"}}, {"result", "🌍"}}}}};
  size_t events = 0;
  detail::Broker broker(
      endpoints, {.replay = &tape}, 1, [](NodeID, size_t) { return "value.echo"; },
      [&](std::string_view) { ++events; });
  const auto offset = CallMagic.size() + version.size();
  auto key = capabilityKey("value.echo", echo);
  auto data = packet().substr(0, offset + CallKey);
  data.append(key.bytes.begin(), key.bytes.end());
  data.append("\3\1\0\0\0\2", 6);
  data.append(7, '\0');
  data += '\2';
  data.append(16, '\0');
  data += "π";
  for (size_t n = CallMagic.size(); n < data.size(); ++n)
    EXPECT_FALSE(broker.accept(data.substr(0, n), {}));
  EXPECT_THROW(broker.accept(data + "!", {}), Error);
  for (auto index : {offset + CallPayload + 1, offset + CallHeader + 7,
                     offset + CallHeader + 8, offset + CallHeader + 23, data.size() - 1}) {
    auto bad = data;
    bad[index] ^= 0x40;
    EXPECT_THROW(broker.accept(bad, {}), Error);
  }
  EXPECT_EQ(events, 0u);
  EXPECT_THROW(resultPacket(std::vector<int64_t>{4, 0}, "🌍"), Error);
  EXPECT_THROW(resultPacket(std::vector<int64_t>{1}, "🌍"), Error);
  EXPECT_THROW(resultPacket(std::vector<int64_t>{MaxExternalBytes + 1},
                            std::string(MaxExternalBytes + 1, 'a')),
               Error);
  EXPECT_EQ(broker.accept(data, {}), resultPacket(std::vector<int64_t>{4}, "🌍"));
  EXPECT_EQ(events, 1u);
  broker.finish(subject);
}

TEST(Capabilities, BrokerChecksSiteKeyAndCanonicalLanesBeforeConsumingReplay) {
  auto input = replay({row()});
  size_t events = 0;
  auto resolve = [](NodeID id, size_t site) {
    if (id != subject || site != 1)
      throw Error("worker", "unknown call");
    return "device.read";
  };
  auto event = [&](std::string_view kind) {
    EXPECT_EQ(kind, "external_replayed");
    ++events;
  };
  detail::Broker broker(caps, {.replay = &input}, 1, resolve, event);
  auto data = packet();
  auto offset = CallMagic.size() + version.size();
  for (auto index :
       {offset + 1, offset + 18, offset + 19, offset + 50, offset + 52, data.size() - 1}) {
    auto bad = data;
    bad[index] ^= 2;
    EXPECT_THROW(broker.accept(bad, {}), Error);
  }
  EXPECT_EQ(events, 0u);
  EXPECT_THROW(broker.finish(subject), GuardFailure);
  EXPECT_EQ(broker.accept(data, {}), resultPacket(std::vector<int64_t>{-3}));
  EXPECT_EQ(events, 1u);
  EXPECT_THROW(broker.accept(data, {}), GuardFailure);
  broker.finish(subject);
}
} // namespace
} // namespace graphc::test
