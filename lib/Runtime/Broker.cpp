#include "Broker.h"
#include "graphc/API/JSON.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>

namespace graphc::detail {
namespace {
using namespace std::chrono;
constexpr size_t MaxProviderBytes = 64 * 1024;

Array expand(const CallInterface &sig, std::span<const int64_t> inputs) try {
  Array args;
  for (const auto &type : sig.parameters) {
    args.emplace_back(type.expand(inputs.first(type.width())));
    inputs = inputs.subspan(type.width());
  }
  return args;
} catch (const Error &) {
  throw Error("worker", "invalid external argument slots");
}

// A provider receives one JSON request on stdin. The graph supplies no
// executable, environment, flags, files or descriptors. Never forward a
// provider's stdout/stderr or process diagnostics on an error path.
std::vector<int64_t> invoke(const CapabilityGrants::Grant &grant, const std::string &name,
                            const Array &args, Deadline deadline) {
  auto request = json(Object{{"name", name}, {"args", args}}) + "\n";
  if (request.size() > MaxProviderBytes)
    throw Error("capability_limit", "provider request exceeds 64 KiB");
  std::string reply;
  try {
    std::string_view packet[]{request};
    reply =
        supervise(ProcessKind::Provider, grant.command, packet,
                  std::min(deadline, steady_clock::now() + grant.timeout), MaxProviderBytes);
  } catch (const Error &e) {
    if (e.code == "timeout")
      throw Error("capability_timeout", "provider timed out for " + name);
    if (e.code == "capability_response")
      throw Error("capability_response", "provider exceeded 64 KiB for " + name);
    throw Error("capability_failed", "provider failed for " + name);
  }
  try {
    auto response = parseJSON(reply);
    if (response.object().size() == 1)
      return grant.interface.result.flatten(response.at("result"));
  } catch (const Error &) {
  }
  throw Error("capability_response", "invalid provider result for " + name);
}
} // namespace

Broker::Broker(const Capabilities &caps, ExternalCalls calls, size_t cases, Resolve resolve,
               Event event)
    : calls(calls), cases(cases), resolve(std::move(resolve)), event(std::move(event)) {
  if (calls.live && calls.replay)
    throw Error("capability", "choose live calls or replay");
  if (caps.empty()) {
    if (calls.live || calls.replay)
      throw Error("capability", "function declares no external capabilities");
    return;
  }
  if (!calls.live && !calls.replay)
    throw Error("capability_denied",
                "external calls require explicit live grants or a replay");
  // Check every declaration up front, even for an untaken branch.
  for (const auto &[name, sig] : caps) {
    auto *grant = calls.live ? &calls.live->require(name, sig) : nullptr;
    endpoints.emplace(
        name, Endpoint{sig, capabilityKey(name, sig), grant, grant ? grant->maxCalls : 0});
  }
  if (calls.replay) {
    validateReplay(*calls.replay, caps, cases);
    return;
  }
  record = Object{
      {"format", ReplayFormat}, {"capabilities", capabilityTable(caps)}, {"calls", Array{}}};
  bytes = json(record).size();
  if (bytes > MaxReplayBytes)
    throw Error("capability_limit", "capability table exceeds recording budget");
}

std::optional<std::string> Broker::accept(std::string_view packet, Deadline deadline) {
  auto frame = protocol::parseCall(packet, GRAPHC_WORKER_VERSION, cases);
  if (!frame)
    return std::nullopt;
  const auto &call = *frame;
  auto name = resolve(call.origin, call.site);
  auto it = endpoints.find(name);
  if (call.index < lastCase || it == endpoints.end() || call.key != it->second.key)
    throw Error("worker", "external call disagrees with checked capability");
  auto &endpoint = it->second;
  const auto &sig = endpoint.interface;
  if (call.inputs.size() != sig.inputWidth() || call.width != sig.result.width())
    throw Error("worker", "incorrect external call widths");
  lastCase = call.index;
  auto args = expand(sig, call.inputs);
  std::vector<int64_t> result;
  try {
    if (index >= protocol::MaxCalls)
      throw Error("capability_limit", "external calls exceed the batch limit of 256");
    if (calls.replay) {
      const auto &entries = calls.replay->at("calls").array();
      if (index >= entries.size() ||
          entries[index].at("case").unsignedInteger() != call.index ||
          entries[index].at("name").string() != name ||
          sig.flatten(entries[index].at("args").array()) != call.inputs)
        throw Error("replay_mismatch", "unexpected call to " + name + " at recording index " +
                                           std::to_string(index));
      result = sig.result.flatten(entries[index].at("result"));
      event("external_replayed");
    } else {
      if (!endpoint.remaining)
        throw Error("capability_limit", "call budget exhausted for " + name);
      --endpoint.remaining;
      result = invoke(*endpoint.grant, name, args, deadline);
      event("external_call");
      Value row = Object{{"case", call.index},
                         {"name", name},
                         {"args", std::move(args)},
                         {"result", sig.result.expand(result)}};
      bytes += json(row).size() + (rows.empty() ? 0 : 1);
      if (bytes > MaxReplayBytes)
        throw Error("capability_limit", "recording exceeds 256 KiB");
      rows.push_back(std::move(row));
    }
  } catch (const Error &error) {
    throw GuardFailure(error.code, error.what(), call.origin.str(), call.index, call.site);
  }
  ++index;
  return protocol::resultPacket(result);
}

void Broker::finish(NodeID subject) {
  if (calls.replay && calls.replay->at("calls").array().size() != index)
    throw GuardFailure("replay_mismatch", "unused calls at end of recording", subject.str(),
                       cases - 1);
  if (calls.live && calls.recording) {
    record["calls"] = std::move(rows);
    *calls.recording = std::move(record);
  }
}
} // namespace graphc::detail
