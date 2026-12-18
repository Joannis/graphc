#include "graphc/Runtime/Capabilities.h"
#include "Buffers.h"
#include "graphc/API/JSON.h"
#include "graphc/Runtime/Protocol.h"

namespace graphc {
CapabilityGrants CapabilityGrants::parse(const Value &document) try {
  if (document.object().size() != 2 || document.at("format").string() != Format)
    throw Error("grant", "expected graphc.capabilities/1 and grants");
  const auto &items = document.at("grants").object();
  if (items.empty() || items.size() > MaxCapabilities)
    throw Error("grant", "expected 1..32 grants");
  CapabilityGrants result;
  for (const auto &[name, value] : items) {
    if (!validCapability(name) || value.object().size() != 4)
      throw Error("grant", "invalid grant name or fields");
    auto sig = CallInterface::external(value.at("interface"));
    const auto &command = value.at("command").array();
    auto limit = value.at("max_calls").unsignedInteger();
    auto timeout = value.at("timeout_ms").unsignedInteger();
    if (!limit || limit > protocol::MaxCalls || !timeout || timeout > 60000)
      throw Error("grant", "expected max_calls 1..256 and timeout_ms 1..60000");
    if (command.empty() || command.size() > 32 || !command.front().string().starts_with('/'))
      throw Error("grant",
                  "expected an absolute provider path and at most 31 fixed arguments");
    std::vector<std::string> argv;
    for (const auto &arg : command) {
      auto &word = arg.string();
      if (word.size() > 4096 || word.find(char(0)) != std::string::npos)
        throw Error("grant", "invalid provider argument");
      argv.push_back(word);
    }
    result.grants.emplace(name, Grant{std::move(sig), std::move(argv), limit,
                                      std::chrono::milliseconds(timeout)});
  }
  return result;
} catch (const Error &error) {
  if (error.code == "grant")
    throw;
  // Do not echo configuration data (including argv) into diagnostics.
  throw Error("grant", "invalid capability interface, command or budget");
}

const CapabilityGrants::Grant &CapabilityGrants::require(std::string_view name,
                                                         const CallInterface &sig) const {
  auto it = grants.find(name);
  if (it == grants.end() || it->second.interface != sig)
    throw Error("capability_denied", "no matching host grant for " + std::string(name));
  return it->second;
}

Object CapabilityGrants::describe() const {
  Object result;
  for (const auto &[name, grant] : grants)
    result.emplace(name, Object{{"interface", grant.interface.value()},
                                {"max_calls", grant.maxCalls},
                                {"timeout_ms", grant.timeout.count()}});
  return result;
}

std::string_view replayFormat(const Capabilities &caps) {
  for (auto &[_, sig] : caps)
    if (sig.buffers)
      return BufferedReplayFormat;
  return ReplayFormat;
}

void validateReplay(const Value &replay, const Capabilities &caps, size_t cases) try {
  if (caps.empty() || replay.object().size() != 3 ||
      replay.at("format").string() != replayFormat(caps) ||
      replay.at("capabilities").object() != capabilityTable(caps))
    throw Error("replay", "expected " + std::string(replayFormat(caps)) +
                              " with the exact capability interfaces");
  const auto &rows = replay.at("calls").array();
  if (rows.size() > protocol::MaxCalls || json(replay).size() > MaxReplayBytes)
    throw Error("replay", "recording exceeds 256 calls or 256 KiB");
  size_t previous = 0;
  for (const auto &row : rows) {
    auto index = row.at("case").unsignedInteger();
    auto it = caps.find(row.at("name").string());
    if (row.object().size() != 4 || it == caps.end() || index < previous || index >= cases)
      throw Error("replay", "invalid recorded call or case order");
    previous = index;
    auto &sig = it->second;
    const auto &args = row.at("args").array();
    sig.validate(args);
    sig.result.validate(row.at("result"));
    if (sig.buffers) {
      for (size_t i = 0; i < args.size(); ++i)
        if (sig.parameters[i].collection())
          (void)detail::encodeBuffer(sig.parameters[i], args[i], sig.buffers->inputs[i]);
      if (sig.result.collection())
        (void)detail::encodeBuffer(sig.result, row.at("result"), sig.buffers->output);
    }
  }
} catch (const Error &error) {
  if (error.code == "replay")
    throw;
  throw Error("replay", "malformed recording or incorrect external value type");
}

Value replayIdentity(const Value &replay) {
  return Object{{"format", replay.at("format")},
                {"digest", hash("replay", encode(replay)).hex()},
                {"calls", replay.at("calls").array().size()}};
}
void ExternalCalls::describe(Object &result) const {
  if (!live && !replay)
    return;
  if (live && (!recording || recording->isNull()))
    throw Error("capability", "no live recording was captured");
  auto summary = replayIdentity(replay ? *replay : *recording).object();
  summary.emplace("mode", live ? "live" : "replay");
  result.emplace("external", std::move(summary));
  if (live)
    result.emplace("replay", *recording);
}
} // namespace graphc
