#pragma once
#include "../../lib/Runtime/TaskRuntime.h"
#include "graphc/Lowering/Compiler.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Semantics/Tasks.h"
#include <limits>

namespace graphc::worker {
static_assert(MaxChannels + 1 == GC_TASK_JOBS && MaxWorkers == GC_TASK_WORKERS &&
              MaxSlots == GC_TASK_SLOTS && MaxParameters == GC_TASK_ARGS);

// Decode untrusted sizes before any fork or indirect call. Only fixed
// frame thunks for this exact entry can be selected. Never resolve a
// graph-supplied string as a process or runtime symbol.
template <class Resolve>
GCTaskPlan taskPlan(const Value &schedule, NodeID entry, unsigned in, unsigned out,
                    size_t cases, Resolve resolve) {
  auto number = [](const Value &value) {
    auto n = value.unsignedInteger();
    if (n > std::numeric_limits<unsigned>::max())
      throw Error("protocol", "out of range task size");
    return static_cast<unsigned>(n);
  };
  auto &jobs = schedule.at("steps").array();
  if (schedule.object().size() != 4 || jobs.size() < 2 || jobs.size() > GC_TASK_JOBS ||
      cases > protocol::MaxTaskLaunches / jobs.size())
    throw Error("protocol", "invalid task group size");
  GCTaskPlan plan{};
  plan.workers = number(schedule.at("workers"));
  plan.deadline_ms = number(schedule.at("deadline_ms"));
  plan.input_width = in;
  plan.output_width = out;
  plan.channel_bytes = number(schedule.at("channel_bytes"));
  for (auto &step : jobs) {
    auto &args = step.at("args").array();
    if (step.object().size() != 4 || args.size() > GC_TASK_ARGS)
      throw Error("protocol", "invalid task descriptor");
    auto &job = plan.jobs[plan.count++];
    job.width = number(step.at("width"));
    job.error_width = number(step.at("error_width"));
    for (auto &arg : args) {
      auto &source = arg.array();
      if (source.size() != 3)
        throw Error("protocol", "invalid channel descriptor");
      job.args[job.count++] = {number(source[0]), number(source[1]), number(source[2])};
    }
    auto target = NodeID::parse(step.at("target").string());
    job.call = resolve(taskSymbol(entry, target));
  }
  if (!gc_task_validate(&plan))
    throw Error("protocol", "invalid task schedule");
  return plan;
}
} // namespace graphc::worker
