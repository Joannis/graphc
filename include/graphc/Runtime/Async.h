#pragma once
#include "graphc/Runtime/Runner.h"

namespace graphc {
// A protected scheduling declaration with ordinary typed event reducers.
// A message, the initial state, and a task result share one inline type.
struct AsyncPlan {
  static constexpr std::string_view Format = "graphc.async/1";
  static constexpr size_t MaxWorkers = 8, MaxTasks = 64, MaxMessages = 32, MaxSteps = 4096;
  std::vector<NodeID> handlers;
  size_t workers, tasks, mailbox, steps, deadlineMs;

  static AsyncPlan parse(const Value &);
  static Type events(const Type &);
  static Type actions(const Type &);
  static Signature interface(const Type &);
  void validate() const;
  Type check(const Snapshot &) const;
};

// Scheduling threads own no graph access. Every user transition is delegated
// to the same isolated, cancellable worker path as a synchronous execution.
class AsyncRun {
public:
  AsyncRun(AsyncPlan plan, Type stateType, Runner::Prepared code, Value initial);
  AsyncRun(const AsyncRun &) = delete;
  ~AsyncRun();
  Object poll(uint64_t sequence, size_t waitMs, size_t limit);
  Object send(uint64_t sequence, const Value &);
  Object status();
  Object cancel(uint64_t sequence);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};
} // namespace graphc
