#pragma once
#include "graphc/Graph/Value.h"
#include <chrono>
#include <functional>

namespace graphc::detail {
using Deadline = std::chrono::steady_clock::time_point;
using OnCall = std::function<std::optional<std::string>(std::string_view)>;

// A fixed argv and an empty environment. Providers are single-shot and own
// a separate process group. Only the worker may exchange intermediate frames.
enum class ProcessKind { Worker, Provider };
std::string supervise(ProcessKind kind, std::vector<std::string> command,
                      std::string_view input, Deadline deadline, size_t limit,
                      const OnCall &onCall = {});
} // namespace graphc::detail
