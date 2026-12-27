#include "../TestStore.h"
#include "../../lib/Runtime/Broker.h"
#include "graphc/API/JSON.h"
#include "graphc/Runtime/Protocol.h"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace graphc;
using namespace std::chrono;
using namespace std::chrono_literals;

std::string fixtureFrame(NodeID id, const CallInterface &contract) {
  auto key = capabilityKey("fixture.observe", contract);
  std::string packet(protocol::CallMagic);
  packet += Runner().identity().at("implementation").string();
  std::string header(protocol::CallHeader + 8, '\0');
  for (size_t i = 0; i < id.bytes.size(); ++i)
    header[protocol::CallNode + i] = static_cast<char>(id.bytes[i]);
  for (size_t i = 0; i < key.bytes.size(); ++i)
    header[protocol::CallKey + i] = static_cast<char>(key.bytes[i]);
  header[protocol::CallSite + 1] = 1;
  header[protocol::CallInputs] = 1;
  header[protocol::CallOutputs] = 1;
  header.back() = 42;
  return packet + header;
}
} // namespace

int main() {
  graphc::test::TemporaryStore scratch;
  const auto ready = scratch.dir / "ready";
  const auto origin = NodeID::named("offline-broker-cancellation-fixture");
  const Value signature = Object{{"params", Array{"u32"}}, {"result", "f64"}};
  const Capabilities capabilities{{"fixture.observe", CallInterface::external(signature)}};
  const auto provider = R"(read -r request || exit 2
printf '%s\n' "$$" > "$1/pid"
printf 'effect finished\n' > "$1/receipt"
: > "$1/ready"
exec /bin/sleep 15)";
  Value grant = Object{{"interface", signature}, {"max_calls", 1}, {"timeout_ms", 8000},
                       {"command", Array{"/bin/sh", "-c", provider, "fixture", scratch.dir.string()}}};
  auto grants = CapabilityGrants::parse(Object{{"format", CapabilityGrants::Format},
      {"grants", Object{{"fixture.observe", grant}}}});
  detail::Broker broker(capabilities, ExternalCalls{.live = &grants}, 1,
      [origin](NodeID caller, size_t site) { return caller == origin && site == 1 ? "fixture.observe" : ""; },
      [](std::string_view) {});
  std::atomic<bool> cancelled{false};
  std::jthread signal([&](std::stop_token stop) {
    const auto deadline = steady_clock::now() + 5s;
    while (!stop.stop_requested() && steady_clock::now() < deadline) {
      if (std::filesystem::exists(ready)) {
        cancelled.store(true);
        return;
      }
      std::this_thread::sleep_for(5ms);
    }
  });
  const auto started = steady_clock::now();
  std::string outcome;
  try {
    broker.accept(fixtureFrame(origin, capabilities.at("fixture.observe")), started + 10s, &cancelled);
  } catch (const Error &error) {
    outcome = error.code;
  }
  signal.join();
  pid_t providerPid = 0;
  std::ifstream(scratch.dir / "pid") >> providerPid;
  errno = 0;
  const bool reaped = providerPid > 0 && kill(providerPid, 0) == -1 && errno == ESRCH;
  std::string receipt;
  std::getline(std::ifstream(scratch.dir / "receipt"), receipt);
  const bool effectKept = receipt == "effect finished";
  const auto elapsed = duration_cast<milliseconds>(steady_clock::now() - started);
  std::cout << json(Object{{"outcome", outcome}, {"elapsed_ms", elapsed.count()},
                           {"provider_reaped", reaped}, {"prior_effect_receipt_kept", effectKept}}) << '\n';
  return cancelled && reaped && effectKept && outcome == "cancelled" ? 0 : 1;
}
