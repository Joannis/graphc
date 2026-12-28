#pragma once
#include "graphc/Graph/Value.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <span>

namespace graphc::detail {
using Deadline = std::chrono::steady_clock::time_point;
using OnCall = std::function<std::optional<std::string>(std::string_view)>;

// A fixed argv and an empty environment. Providers are single-shot and own
// a separate process group. Only the worker may exchange intermediate frames.
// Borrow request parts for the synchronous transfer. No contiguous packet is
// needed for the input snapshot, large arguments and linked object bytes.
enum class ProcessKind { Worker, TaskWorker, Provider, DeviceWorker };
std::string supervise(ProcessKind kind, std::vector<std::string> command,
                      std::span<const std::string_view> input, Deadline deadline,
                      size_t limit, const OnCall &onCall = {},
                      const std::atomic<bool> *cancel = nullptr);
} // namespace graphc::detail
