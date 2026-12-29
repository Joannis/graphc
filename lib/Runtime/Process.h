#pragma once
#include "graphc/Graph/Value.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <span>

namespace graphc::detail {
using Deadline = std::chrono::steady_clock::time_point;
using OnCall = std::function<std::optional<std::string>(std::string_view)>;

// A fixed argv and an empty environment. Providers are single-shot and own
// a separate process group. Only the worker may exchange intermediate frames.
// Borrow request parts for the synchronous transfer. No contiguous packet is
// needed for the input snapshot, large arguments and linked object bytes.
struct WorkerTimings {
  uint64_t startup = 0, transfer = 0, link = 0, links = 0, processes = 0;
  uint64_t setup = 0, response = 0, exit = 0;
  uint64_t templateFallbacks = 0, templateStartupFailures = 0;
  bool transferred = false, activated = false;
};

enum class ProcessKind { Worker, TaskWorker, Provider, DeviceWorker };
std::string supervise(ProcessKind kind, std::vector<std::string> command,
                      std::span<const std::string_view> input, Deadline deadline,
                      size_t limit, const OnCall &onCall = {},
                      const std::atomic<bool> *cancel = nullptr,
                      WorkerTimings *timings = nullptr);

// A standalone link-only process. Each run passes a new private socket to
// one child. A failed operation requires destroying the template.
class WorkerTemplate {
public:
  WorkerTemplate(const std::string &binary, std::string_view workerStamp,
                 std::span<const std::string_view> plan, Deadline, const std::atomic<bool> *,
                 WorkerTimings &);
  ~WorkerTemplate();
  std::optional<std::string> run(std::span<const std::string_view> request, Deadline,
                                 size_t limit, const std::atomic<bool> *, WorkerTimings &);

private:
  struct State;
  std::unique_ptr<State> state;
};
} // namespace graphc::detail
