#pragma once
#include "graphc/Semantics/Function.h"
#include <functional>

namespace graphc {
inline constexpr std::string_view TaskFormat = "graphc.tasks/1";
inline constexpr size_t MaxChannels = 16, MaxWorkers = 8;
inline constexpr size_t MaxChannelBytes = MaxChannels * MaxSlots * sizeof(int64_t);
inline constexpr unsigned MaxTaskDeadline = 60000;

// A task group's executable meaning is a checked sequence of ordinary
// calls. The parallel host may evaluate independent pure calls early, but
// it commits their outcomes in this order.
class TaskGroup {
public:
  static TaskGroup parse(const Value &);
  Value body(const Value &resultType) const;
  // Lower only after resolving interfaces and type checking the expansion.
  // Source labels never enter the execution protocol.
  Value lower(const Signature &, const std::function<Signature(NodeID)> &resolve) const;

private:
  struct Source {
    bool channel;
    size_t index;
  };
  struct Job {
    NodeID target;
    std::vector<Source> args;
    bool cancel;
  };
  std::vector<Job> jobs;
  size_t workers, deadline, budget;
};

Value taskSchedule(const Snapshot &, NodeID);
Object describeTasks(const Value &schedule);
} // namespace graphc
