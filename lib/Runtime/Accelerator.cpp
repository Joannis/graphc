#include "Process.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Runtime/Runner.h"
#include <bit>

namespace graphc {
Array Runner::executeMetal(Engine &engine, NodeID subject, std::span<const Row> cases,
                           bool compare, Object &observation) const {
  if (cases.empty() || cases.size() > protocol::MaxCases)
    throw Error("limit", "Metal requires 1..256 cases", subject.str());
  auto shader = engine.run("metal", subject);
  auto sig = readSignature(engine.view(), subject);
  Array columns(sig.parameters.size(), Array{});
  for (const Array &args : cases) {
    auto words = sig.flatten(args);
    if (words.size() != columns.size())
      throw Error("accelerator", "invalid scalar kernel signature", subject.str());
    for (size_t i = 0; i < words.size(); ++i)
      std::get<Array>(columns[i].data).emplace_back(static_cast<uint32_t>(words[i]));
  }
  std::optional<Array> reference;
  auto deadline = std::chrono::steady_clock::now() + timeout;
  if (compare || sig.result == Type::F32) {
    reference = executeRows(engine, subject, cases);
    engine.event("jit_link");
  }
  auto request = encode(Object{{"format", "graphc.metal/1"},
                               {"worker", GRAPHC_WORKER_VERSION},
                               {"source", std::move(shader.bytes)},
                               {"columns", std::move(columns)}});
  std::string_view input[]{request};
  auto reply = decode(detail::supervise(
      detail::ProcessKind::Worker, {binary.string(), "--metal"}, input, deadline, 64 * 1024));
  if (reply.at("worker") != GRAPHC_WORKER_VERSION)
    throw Error("worker", "accelerator implementation mismatch", subject.str());
  if (auto *error = reply.find("error"))
    throw Error(error->string(), reply.at("message").string(), subject.str());
  auto &words = reply.at("words").array();
  auto group = reply.at("group").unsignedInteger();
  if (reply.at("format") != "graphc.metal/1" || words.size() != cases.size() ||
      reply.at("threads").unsignedInteger() != cases.size() || !group || cases.size() % group)
    throw Error("worker", "invalid accelerator reply", subject.str());
  Array result;
  for (auto &raw : words) {
    auto value = raw.unsignedInteger();
    if (value > UINT32_MAX)
      throw Error("worker", "invalid accelerator word", subject.str());
    int64_t slot = value;
    if (sig.result == Type::I32)
      slot = std::bit_cast<int32_t>(static_cast<uint32_t>(value));
    if (sig.result == Type::F32 && value == 0x80000000u)
      slot = 0;
    result.push_back(sig.result.expand({&slot, 1}));
    if (reference && result.back() != reference->at(result.size() - 1))
      throw Error("device_mismatch",
                  "Metal disagrees with CPU at row " + std::to_string(result.size() - 1),
                  subject.str());
  }
  observation = {{"backend", "metal"},
                 {"device", reply.at("device").string()},
                 {"kernel", shader.output.hex()},
                 {"threads", cases.size()},
                 {"group", group},
                 {"cpu_compared", bool(reference)}};
  return result;
}
} // namespace graphc
