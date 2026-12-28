#include "graphc/Runtime/Tensor.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <iterator>

namespace graphc::tensor {
namespace {
static_assert(Tile == protocol::MaxGrid);
using Clock = std::chrono::steady_clock;

size_t element(const Stage &stage, size_t source, size_t lane) {
  auto &strides = stage.strides.at(source);
  size_t offset = 0;
  for (size_t i = stage.iteration.size(); i > 0; --i) {
    auto dim = stage.iteration.at(i - 1);
    offset += strides.at(i - 1) * (lane % dim);
    lane /= dim;
  }
  return offset;
}

struct Dispatch {
  Engine &engine;
  const Runner &runner;
  const Placement &placement;
  Clock::time_point deadline;
  size_t calls = 0, grids = 0, compared = 0, index = 0, stepCalls = 0;
  std::set<std::string> hardware{};

  void checkTime() const {
    engine.invocation().check();
    if (Clock::now() >= deadline)
      throw Error("timeout", "tensor execution deadline reached");
  }

  template <typename Row> Array evaluate(NodeID kernel, size_t count, Row row) {
    Array result;
    result.reserve(count);
    auto &device = placement.devices.at(index);
    auto backend = deviceQuery(device);
    Runner::Grid grid{placement.units, deadline};
    if (!backend.empty())
      grid.shader = placement.shaders.at({std::string(backend), kernel});
    for (size_t base = 0; base < count; base += Tile) {
      checkTime();
      auto length = std::min(Tile, count - base);
      std::vector<Array> storage;
      storage.reserve(length);
      for (size_t i = 0; i < length; ++i)
        storage.push_back(row(i + base));
      std::vector<Runner::Row> rows(storage.begin(), storage.end());
      Array values;
      try {
        if (!backend.empty()) {
          Object observation;
          values =
              runner.executeAccelerator(engine, kernel, rows, device, observation, &grid);
          hardware.insert(observation.at("device").string());
          compared += length;
        } else {
          values = runner.executeGrid(engine, kernel, rows, grid);
          engine.event("jit_link");
        }
      } catch (const GuardFailure &e) {
        auto lane = stepCalls + e.index;
        GuardFailure failure(e.code,
                             "tensor step " + std::to_string(index) + " call " +
                                 std::to_string(lane) + ": " + e.what(),
                             e.node, lane, e.site);
        failure.location = e.location;
        throw failure;
      }
      checkTime();
      if (values.size() != length)
        throw Error("worker", "unexpected tensor result count", kernel.str());
      std::move(values.begin(), values.end(), std::back_inserter(result));
      ++grids;
      calls += length;
      stepCalls += length;
    }
    return result;
  }

  Array reduce(const Stage &stage, Array work) {
    size_t width = stage.iteration.back(), blocks = stage.lanes / width;
    if (width == 1)
      return work;
    if (stage.order == "left") {
      Array result;
      result.reserve(blocks);
      for (size_t i = 0; i < blocks; ++i)
        result.emplace_back(std::move(work.at(i * width)));
      for (size_t j = 1; j < width; ++j)
        result = evaluate(*stage.kernel, blocks, [&](size_t i) {
          return Array{result.at(i), work.at(i * width + j)};
        });
      return result;
    }
    while (width > 1) {
      auto pairs = width / 2;
      auto level = evaluate(*stage.kernel, blocks * pairs, [&](size_t lane) {
        size_t first = (lane / pairs) * width + 2 * (lane % pairs);
        return Array{work.at(first), work.at(first + 1)};
      });
      if (width % 2 == 0)
        work = std::move(level);
      else {
        // Pair adjacent values within each output. Carry the last odd
        // value unchanged. The declared tree never requires an identity.
        Array next;
        next.reserve(blocks * (pairs + 1));
        for (size_t block = 0; block < blocks; ++block) {
          for (size_t i = 0; i < pairs; ++i)
            next.emplace_back(std::move(level.at(block * pairs + i)));
          next.emplace_back(std::move(work.at((block + 1) * width - 1)));
        }
        work = std::move(next);
      }
      width = (width + 1) / 2;
    }
    return work;
  }

  Array run(const Stage &stage, const std::vector<Array> &buffers) {
    checkTime();
    auto input = [&](size_t source, size_t lane) -> const Value & {
      return buffers.at(stage.args.at(source)).at(element(stage, source, lane));
    };
    Array data;
    if (stage.op == "map" || stage.product) {
      auto id = stage.product ? *stage.product : *stage.kernel;
      data = evaluate(id, stage.lanes, [&](size_t lane) {
        Array args;
        args.reserve(stage.args.size());
        for (size_t s = 0; s < stage.args.size(); ++s)
          args.push_back(input(s, lane));
        return args;
      });
    } else {
      data.reserve(stage.lanes);
      for (size_t i = 0; i < stage.lanes; ++i)
        data.push_back(input(0, i));
    }
    if (!stage.order.empty())
      return reduce(stage, std::move(data));
    return data;
  }
};
} // namespace

Object execute(Engine &engine, const Runner &runner, const Plan &plan,
               const Placement &placement, const Array &args) {
  Dispatch dispatch{engine, runner, placement,
                    std::min(engine.invocation().deadline, Clock::now() + runner.timeout)};
  std::vector<Array> buffers;
  buffers.reserve(plan.buffers.size());
  // Keep stable plan indices, but retain values only until their last consumer.
  std::vector<size_t> uses(plan.buffers.size());
  for (auto &stage : plan.stages)
    for (auto source : stage.args)
      ++uses.at(source);
  for (auto output : plan.outputs)
    ++uses.at(output);
  for (size_t i = 0; i < plan.inputs; ++i) {
    auto &arg = args.at(i);
    auto &input = plan.buffers.at(i);
    auto *type = arg.find("type");
    if (arg.object().size() != (type ? 3u : 2u) || (type && *type != input.type.value()) ||
        arg.at("shape") != Array(input.shape.begin(), input.shape.end()))
      throw Error("tensor", "unexpected tensor descriptor at input " + std::to_string(i));
    auto &values = arg.at("values").array();
    if (values.size() != input.elements())
      throw Error("tensor",
                  "tensor value count differs from shape at input " + std::to_string(i));
    auto &data = buffers.emplace_back();
    data.reserve(values.size());
    for (auto &value : values)
      data.push_back(input.type.expand(input.type.flatten(value)));
  }
  for (auto &stage : plan.stages) {
    dispatch.stepCalls = 0;
    auto before = dispatch.grids;
    auto data = dispatch.run(stage, buffers);
    if (data.size() != plan.buffers.at(buffers.size()).elements() ||
        dispatch.stepCalls != stage.calls || dispatch.grids - before != stage.grids)
      throw Error("tensor", "executed work differs from tensor plan");
    for (auto source : stage.args)
      if (--uses.at(source) == 0)
        Array{}.swap(buffers.at(source));
    buffers.push_back(std::move(data));
    ++dispatch.index;
  }
  Array results;
  for (auto i : plan.outputs) {
    auto &buffer = plan.buffers.at(i);
    results.emplace_back(Object{{"shape", Array(buffer.shape.begin(), buffer.shape.end())},
                                {"type", buffer.type.value()},
                                {"values", buffers.at(i)}});
  }
  dispatch.checkTime();
  return {{"results", std::move(results)},
          {"executed_calls", dispatch.calls},
          {"executed_grids", dispatch.grids},
          {"cpu_compared", dispatch.compared},
          {"hardware", Array(dispatch.hardware.begin(), dispatch.hardware.end())}};
}
} // namespace graphc::tensor
