#include "graphc/Runtime/Runner.h"
#include "../Semantics/Sites.h"
#include "Broker.h"
#include "HostObject.h"
#include "Reply.h"
#include "graphc/Runtime/Protocol.h"
#include <llvm/Support/FileSystem.h>

namespace graphc {
namespace {
using namespace std::chrono;
using namespace protocol;

template <class Read, class Compile>
Array executeClosure(const Runner &runner, NodeID subject, const Signature &sig,
                     std::span<const Array> cases, const Input *input,
                     std::vector<std::string> *outputs, ExternalCalls calls,
                     detail::Broker::Event event, Read read, Compile compile) {
  if (cases.empty() || cases.size() > MaxCases)
    throw Error("limit", "worker requires 1..256 cases", subject.str());
  if (sig.effects.output && !outputs)
    throw Error("effects", "missing output capture", subject.str());
  if (sig.effects.input != (input != nullptr))
    throw Error("effects",
                sig.effects.input
                    ? "missing input snapshot"
                    : "unexpected input for a function without the input effect",
                subject.str());
  Array inputs;
  for (const auto &args : cases) {
    sig.validate(args);
    auto flat = sig.flatten(args);
    inputs.emplace_back(Array(flat.begin(), flat.end()));
  }
  std::vector<NodeID> work{subject};
  // Payloads belong to the immutable snapshot. Keep the read made at link
  // time so a loop doesn't append a query dependency for every iteration.
  std::map<NodeID, const Value *> linked{{subject, nullptr}};
  std::map<std::pair<NodeID, size_t>, std::string> sites;
  auto resolve = [&](NodeID origin, size_t site) -> std::string {
    auto key = std::pair{origin, site};
    if (auto match = sites.find(key); match != sites.end())
      return match->second;
    auto unit = linked.find(origin);
    if (unit == linked.end() || !unit->second)
      throw Error("worker", "external call outside the linked program");
    try {
      const auto &payload = *unit->second;
      const auto &expr = detail::sourceExpression(payload.at("body"), site).array();
      if (expr.size() >= 2 && expr[0].string() == "external" &&
          payload.at("capabilities").find(expr[1].string()))
        return sites.emplace(key, expr[1].string()).first->second;
    } catch (const Error &) {
    }
    throw Error("worker", "invalid external call site", origin.str());
  };
  auto broker = [&]() {
    try {
      return detail::Broker(sig.capabilities, calls, cases.size(), resolve, std::move(event));
    } catch (const Error &e) {
      throw e.atNode(subject.str());
    }
  }();
  Array sizes;
  std::string objects;
  for (size_t i = 0; i < work.size(); ++i) {
    auto id = work[i];
    auto bytes = compile(id);
    if (bytes.empty() || bytes.size() > MaxInput - objects.size() || work.size() > MaxUnits)
      throw Error("limit", "program exceeds worker limits", subject.str());
    host::requireNative(bytes, id);
    sizes.emplace_back(bytes.size());
    objects += bytes;
    const auto &source = read(id);
    linked.at(id) = &source.payload;
    for (auto edge : source.dependencies)
      if (edge.kind == DependencyKind::Implementation &&
          linked.try_emplace(edge.target, nullptr).second)
        work.push_back(edge.target);
  }
  if (!runner.binary.is_absolute() || runner.timeout.count() < 1 ||
      runner.timeout > minutes(1))
    throw Error("worker", "expected an absolute worker path and a timeout of 1..60000 ms");
  auto header = encode(Object{{"version", Version},
                              {"worker", GRAPHC_WORKER_VERSION},
                              {"entry", subject.str()},
                              {"framed", sig.framed()},
                              {"writes", sig.effects.output},
                              {"external", !sig.capabilities.empty()},
                              {"data", input ? Value(input->bytes().size()) : Value{}},
                              {"inputs", sig.inputWidth()},
                              {"outputs", sig.result.width()},
                              {"cases", std::move(inputs)},
                              {"sizes", std::move(sizes)}});
  if (header.size() > MaxHeader)
    throw Error("limit", "worker header too large", subject.str());
  std::string packet;
  for (int shift : {24, 16, 8, 0})
    packet.push_back(static_cast<char>((header.size() >> shift) & 255));
  packet += header;
  if (input)
    packet += input->bytes();
  packet += objects;
  Array results;
  std::vector<std::string> captured;
  try {
    auto deadline = steady_clock::now() + runner.timeout;
    detail::OnCall onCall;
    if (!sig.capabilities.empty())
      onCall = [&](std::string_view bytes) { return broker.accept(bytes, deadline); };
    auto response = detail::supervise(
        detail::ProcessKind::Worker, {runner.binary.string()}, packet, deadline,
        MaxResponse + (sig.effects.output ? MaxOutputBytes : 0), onCall);
    results = parseReply(response, GRAPHC_WORKER_VERSION, cases.size(), sig.result.width(),
                         sig.effects.output ? &captured : nullptr);
  } catch (GuardFailure &failure) {
    auto origin = NodeID::parse(failure.node);
    auto unit = linked.find(origin);
    if (unit == linked.end() || !unit->second)
      throw Error("worker", "guard refers to a function outside the linked program");
    if (failure.site) {
      try {
        failure.location =
            detail::sourceLocation("body", unit->second->at("body"), failure.site);
      } catch (const Error &) {
        throw Error("worker", "guard refers to an invalid expression", failure.node);
      }
    }
    throw;
  }
  for (auto &value : results) {
    std::vector<int64_t> slots;
    for (const auto &word : value.array())
      slots.push_back(word.integer());
    try {
      value = sig.result.expand(slots);
    } catch (const Error &e) {
      throw Error("worker", e.what(), subject.str());
    }
  }
  broker.finish(subject);
  if (outputs)
    *outputs = std::move(captured);
  return results;
}
} // namespace

Runner Runner::sibling(const char *argv0) {
  static int anchor;
  auto exe = std::filesystem::path(llvm::sys::fs::getMainExecutable(argv0, &anchor));
  return {exe.parent_path() / "graph-runner"};
}

std::string_view Runner::isolation() {
#ifdef GRAPHC_SECCOMP
  return "linux_seccomp";
#else
  return "process";
#endif
}

Value Runner::identity() const {
  return Object{{"worker", protocol::Version},
                {"implementation", GRAPHC_WORKER_VERSION},
                {"isolation", isolation()},
                {"max_cases", protocol::MaxCases},
                {"max_data", MaxInputBytes},
                {"max_output", MaxOutputBytes},
                {"max_external_calls", MaxCalls},
                {"max_replay", MaxReplayBytes},
#ifdef GRAPHC_SANITIZED
                {"sanitized", true},
#else
                {"sanitized", false},
#endif
                {"timeout_ms", timeout.count()},
                {"depth", MaxCallDepth},
                {"max_input", protocol::MaxInput}};
}

Value Runner::execute(Engine &e, NodeID id, const Array &args, std::string *entryObject,
                      const Input *input, std::string *output, const ObjectPins *verified,
                      ExternalCalls calls) const {
  std::vector<std::string> bytes;
  auto results = executeMany(e, id, std::span(&args, 1), entryObject, input,
                             output ? &bytes : nullptr, verified, calls);
  if (output)
    *output = bytes.empty() ? std::string{} : std::move(bytes.front());
  return std::move(results.front());
}
Value Runner::execute(Context &ctx, NodeID id, const Array &args, const Input *input,
                      std::string *output, const Value *replay) const {
  std::vector<std::string> bytes;
  auto results =
      executeMany(ctx, id, std::span(&args, 1), input, output ? &bytes : nullptr, replay);
  if (output)
    *output = bytes.empty() ? std::string{} : std::move(bytes.front());
  return std::move(results.front());
}
Array Runner::executeMany(Engine &e, NodeID id, std::span<const Array> cases,
                          std::string *entryObject, const Input *input,
                          std::vector<std::string> *outputs, const ObjectPins *verified,
                          ExternalCalls calls) const {
  return executeClosure(
      *this, id, readSignature(e.view(), id), cases, input, outputs, calls,
      [&](std::string_view name) { e.event(name); },
      [&](NodeID n) -> const Node & { return e.view().at(n); },
      [&](NodeID n) {
        auto object = e.run("compile", n);
        if (verified) {
          auto pin = verified->find(n);
          if (pin == verified->end() || pin->second != object.output)
            throw Error("nonreproducible", "worker object differs from release evidence",
                        n.str());
        }
        if (entryObject && id == n)
          *entryObject = object.bytes;
        return std::move(object.bytes);
      });
}
Array Runner::executeMany(Context &ctx, NodeID id, std::span<const Array> cases,
                          const Input *input, std::vector<std::string> *outputs,
                          const Value *replay) const {
  return executeClosure(
      *this, id, readSignature(ctx, id), cases, input, outputs,
      ExternalCalls{.replay = replay}, [&](std::string_view name) { ctx.event(name); },
      [&](NodeID n) { return ctx.read(n); },
      [&](NodeID n) { return ctx.query("compile", n); });
}
} // namespace graphc
