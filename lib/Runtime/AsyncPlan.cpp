#include "graphc/Runtime/Async.h"
#include <set>

namespace graphc {
AsyncPlan AsyncPlan::parse(const Value &data) {
  if (data.object().size() != 7 || data.at("format") != Format)
    throw Error(
        "async",
        "expected graphc.async/1, handlers, workers, tasks, mailbox, steps and deadline_ms");
  auto count = [&](std::string_view key, size_t maximum) {
    auto number = data.at(key).unsignedInteger();
    if (!number || number > maximum)
      throw Error("async", std::string(key) + " must be 1.." + std::to_string(maximum));
    return static_cast<size_t>(number);
  };
  AsyncPlan plan{{},
                 count("workers", MaxWorkers),
                 count("tasks", MaxTasks),
                 count("mailbox", MaxMessages),
                 count("steps", MaxSteps),
                 count("deadline_ms", 60000)};
  auto &handlers = data.at("handlers").array();
  if (handlers.empty() || handlers.size() > 16 || plan.workers > plan.tasks)
    throw Error("async", "expected 1..16 handlers and at least one task per worker");
  std::set<NodeID> seen;
  for (auto &ref : handlers) {
    auto id = NodeID::parse(ref.string());
    if (!seen.insert(id).second)
      throw Error("async", "duplicate task handler", id.str());
    plan.handlers.push_back(id);
  }
  return plan;
}

Type AsyncPlan::events(const Type &state) {
  return Type::record({{"kind", Type::enumeration({"start", "spawned", "message", "sent",
                                                   "joined", "cancelled", "timer", "timeout",
                                                   "full", "closed", "emitted", "yielded"})},
                       {"peer", Type::I64},
                       {"value", state}});
}
Type AsyncPlan::actions(const Type &state) {
  return Type::record(
      {{"kind", Type::enumeration({"spawn", "join", "cancel", "send", "receive", "sleep",
                                   "emit", "done", "yield"})},
       {"peer", Type::I64},
       {"timeout_ms", Type::I64},
       {"value", state}});
}
Signature AsyncPlan::interface(const Type &state) {
  if (state.indirect() || state.width() > (MaxSlots - 3) / 2)
    throw Error("async", "expected an inline task state of at most 30 slots");
  return Signature({events(state), state},
                   Type::record({{"state", state}, {"action", actions(state)}}));
}

void AsyncPlan::validate() const {
  if (handlers.empty() || handlers.size() > 16 || workers == 0 || workers > MaxWorkers ||
      tasks < workers || tasks > MaxTasks || !mailbox || mailbox > MaxMessages || !steps ||
      steps > MaxSteps || !deadlineMs || deadlineMs > 60000 ||
      std::set<NodeID>(handlers.begin(), handlers.end()).size() != handlers.size())
    throw Error("async", "invalid scheduling limits or handlers");
}

Type AsyncPlan::check(const Snapshot &snapshot) const {
  validate();
  auto sig = readSignature(snapshot, handlers.front(), true);
  if (sig.parameters.size() != 2 || sig.hasCollections())
    throw Error("async", "expected (Event, State) -> {action: Action, state: State}",
                handlers.front().str());
  auto state = sig.parameters.back();
  auto required = interface(state);
  for (auto id : handlers)
    if (readSignature(snapshot, id, true) != required)
      throw Error("async", "handler must use the exact pure asynchronous interface",
                  id.str());
  return state;
}
} // namespace graphc
