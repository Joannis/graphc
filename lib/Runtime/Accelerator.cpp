#include "graphc/Lowering/Accelerator.h"
#include "Process.h"
#include "graphc/Runtime/DeviceProtocol.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Runtime/Runner.h"
#include <bit>

namespace graphc {
std::filesystem::path Runner::acceleratorWorker(std::string_view backend) const {
  if (!vendorAccelerator(backend))
    throw Error("device", "unknown vendor accelerator");
  auto path = binary.parent_path() / ("graph-device-" + std::string(backend));
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error))
    throw Error("device_unavailable", std::string(backend) + " worker is not installed");
  return path;
}

std::string_view Runner::acceleratorImplementation() const { return GRAPHC_DEVICE_VERSION; }

Array Runner::executeMetal(Engine &engine, NodeID subject, std::span<const Row> cases,
                           bool compare, Object &observation, const Grid *grid,
                           const ObjectPins *verified,
                           std::optional<Digest> approvedKernel) const {
  return executeAccelerator(engine, subject, cases, compare ? "metal_checked" : "metal",
                            observation, grid, verified, approvedKernel);
}

Array Runner::executeAccelerator(Engine &engine, NodeID subject, std::span<const Row> cases,
                                 std::string_view device, Object &observation,
                                 const Grid *grid, const ObjectPins *verified,
                                 std::optional<Digest> approvedKernel) const {
  const auto &control = engine.invocation();
  control.check();
  auto backend = deviceQuery(device);
  if (backend.empty())
    throw Error("device", "unknown accelerator", subject.str());
  bool vendor = vendorAccelerator(backend);
  if (cases.empty() || cases.size() > (grid ? protocol::MaxGrid : protocol::MaxCases))
    throw Error("limit",
                grid ? "accelerator grid requires 1..8192 lanes"
                     : "accelerator requires 1..256 cases",
                subject.str());
  auto worker = vendor ? acceleratorWorker(backend) : binary;
  auto shader = engine.run(backend, subject);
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
  auto deadline = std::min(control.deadline, std::chrono::steady_clock::now() + timeout);
  if (grid)
    deadline = std::min(deadline, grid->deadline);
  if (vendor || grid || verified || approvedKernel || device == "metal_checked" ||
      scalar == Type::F32) {
    reference = grid ? executeGrid(engine, subject, cases, *grid)
                     : executeRows(engine, subject, cases, nullptr, nullptr, nullptr,
                                   verified, {}, nullptr, control.cancel, deadline);
    engine.event("jit_link");
  }
  auto format = vendor ? protocol::DeviceBatch
                : grid ? protocol::MetalGrid
                       : std::string_view("graphc.metal/2");
  std::string_view implementation = vendor ? GRAPHC_DEVICE_VERSION : GRAPHC_WORKER_VERSION;
  Object frame{{"format", format},
               {"worker", implementation},
               {"source", std::move(shader.bytes)},
               {"threads", cases.size()},
               {"input_words", layout.at("input_words")},
               {"output_words", resultWidth},
               {"columns", std::move(columns)}};
  if (vendor) {
    frame["backend"] = backend;
    frame["grid"] = bool(grid);
  }
  auto request = encode(frame);
  if (request.size() > protocol::MaxHeader)
    throw Error("limit", "accelerator request too large", subject.str());
  std::string_view input[]{request};
  std::vector<std::string> command{worker.string()};
  if (!vendor)
    command.emplace_back("--metal");
  auto reply = decode(detail::supervise(
      vendor ? detail::ProcessKind::DeviceWorker : detail::ProcessKind::Worker,
      std::move(command), input, deadline, protocol::MaxResponse, {}, control.cancel));
  if (reply.at("worker") != implementation || (vendor && reply.at("backend") != backend))
    throw Error("worker", "accelerator implementation mismatch", subject.str());
  if (auto *error = reply.find("error"))
    throw Error(error->string(), reply.at("message").string(), subject.str());
  auto &words = reply.at("words").array();
  auto group = reply.at("group").unsignedInteger();
  bool validGroup = vendor ? group == (backend == "qnn" ? 0u : protocol::DeviceGroup)
                           : group && cases.size() % group == 0;
  if (reply.at("format") != format || words.size() != cases.size() * resultWidth ||
      reply.at("threads").unsignedInteger() != cases.size() || !validGroup ||
      reply.at("device").string().empty())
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
      throw Error("device_mismatch",
                  std::string(backend) + " disagrees with CPU at row " + std::to_string(row),
                  subject.str());
  }
  if (vendor)
    layout["requires_cpu_check"] = true;
  observation = {{"backend", backend},
                 {"device", reply.at("device").string()},
                 {"kernel", shader.output.hex()},
                 {"layout", std::move(layout)},
                 {"threads", cases.size()},
                 {"cpu_compared", bool(reference)}};
  if (group)
    observation["group"] = group;
  if (vendor) {
    observation["worker"] = implementation;
    observation["isolation"] = "process";
  }
  return result;
}
} // namespace graphc
