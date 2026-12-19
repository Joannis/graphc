#include "graphc/Lowering/Accelerator.h"
#include "Process.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Runtime/Runner.h"
#include <bit>

namespace graphc {
Array Runner::executeMetal(Engine &engine, NodeID subject, std::span<const Row> cases,
                           bool compare, Object &observation, const Grid *grid,
                           const ObjectPins *verified,
                           std::optional<Digest> approvedKernel) const {
  if (cases.empty() || cases.size() > (grid ? protocol::MaxGrid : protocol::MaxCases))
    throw Error("limit",
                grid ? "Metal grid requires 1..8192 lanes" : "Metal requires 1..256 cases",
                subject.str());
  auto shader = engine.run("metal", subject);
  if ((grid && shader.output != grid->shader) ||
      (approvedKernel && shader.output != *approvedKernel))
    throw Error("nonreproducible", "device kernel differs from approved plan", subject.str());
  auto sig = readSignature(engine.view(), subject);
  auto layout = acceleratorLayout(sig);
  auto scalar = acceleratorScalar(sig);
  auto resultWidth = sig.result.width();
  Array columns(sig.parameters.size(), Array{});
  for (const Array &args : cases) {
    auto words = sig.flatten(args);
    size_t cursor = 0;
    for (size_t i = 0; i < columns.size(); ++i) {
      auto &values = std::get<Array>(columns[i].data);
      for (size_t j = 0; j < sig.parameters[i].width(); ++j)
        values.emplace_back(static_cast<uint32_t>(words.at(cursor++)));
    }
  }
  std::optional<Array> reference;
  auto deadline = std::chrono::steady_clock::now() + timeout;
  if (grid)
    deadline = std::min(deadline, grid->deadline);
  if (grid || verified || approvedKernel || compare || scalar == Type::F32) {
    reference =
        grid ? executeGrid(engine, subject, cases, *grid)
             : executeRows(engine, subject, cases, nullptr, nullptr, nullptr, verified);
    engine.event("jit_link");
  }
  auto format = grid ? protocol::MetalGrid : std::string_view("graphc.metal/2");
  auto request = encode(Object{{"format", format},
                               {"worker", GRAPHC_WORKER_VERSION},
                               {"source", std::move(shader.bytes)},
                               {"threads", cases.size()},
                               {"input_words", layout.at("input_words")},
                               {"output_words", resultWidth},
                               {"columns", std::move(columns)}});
  if (request.size() > protocol::MaxHeader)
    throw Error("limit", "accelerator request too large", subject.str());
  std::string_view input[]{request};
  auto reply =
      decode(detail::supervise(detail::ProcessKind::Worker, {binary.string(), "--metal"},
                               input, deadline, 256 * 1024));
  if (reply.at("worker") != GRAPHC_WORKER_VERSION)
    throw Error("worker", "accelerator implementation mismatch", subject.str());
  if (auto *error = reply.find("error"))
    throw Error(error->string(), reply.at("message").string(), subject.str());
  auto &words = reply.at("words").array();
  auto group = reply.at("group").unsignedInteger();
  if (reply.at("format") != format || words.size() != cases.size() * resultWidth ||
      reply.at("threads").unsignedInteger() != cases.size() || !group || cases.size() % group)
    throw Error("worker", "invalid accelerator reply", subject.str());
  Array result;
  std::vector<int64_t> slots(resultWidth);
  for (size_t row = 0; row < cases.size(); ++row) {
    for (size_t i = 0; i < resultWidth; ++i) {
      auto value = words[row * resultWidth + i].unsignedInteger();
      if (value > UINT32_MAX)
        throw Error("worker", "invalid accelerator word", subject.str());
      slots[i] = value;
      if (scalar == Type::I32)
        slots[i] = std::bit_cast<int32_t>(static_cast<uint32_t>(value));
      if (scalar == Type::F32 && value == 0x80000000u)
        slots[i] = 0;
    }
    result.push_back(sig.result.expand(slots));
    if (reference && result.back() != reference->at(row))
      throw Error("device_mismatch", "Metal disagrees with CPU at row " + std::to_string(row),
                  subject.str());
  }
  observation = {{"backend", "metal"},
                 {"device", reply.at("device").string()},
                 {"kernel", shader.output.hex()},
                 {"layout", std::move(layout)},
                 {"threads", cases.size()},
                 {"group", group},
                 {"cpu_compared", bool(reference)}};
  return result;
}
} // namespace graphc
