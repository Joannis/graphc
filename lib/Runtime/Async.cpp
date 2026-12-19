#include "graphc/Runtime/Async.h"
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace graphc {
namespace {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using Ms = std::chrono::milliseconds;
enum class Phase { Ready, Running, Waiting, Done, Cancelled };
struct Envelope {
  size_t sender;
  Value value;
};
struct Task {
  size_t id, parent, handler;
  Value state, event, result, pending;
  std::deque<Envelope> inbox;
  Phase phase = Phase::Ready;
  std::string operation;
  int64_t peer = 0;
  Time wake = Time::max();
  bool executing = false, joined = false;
  std::atomic<bool> stop = false;

  Task(size_t id, size_t parent, size_t handler, Value initial)
      : id(id), parent(parent), handler(handler), state(std::move(initial)) {}
  bool ended() const { return phase == Phase::Done || phase == Phase::Cancelled; }
};

void bounded(const Value &value) {
  if (encode(value).size() > 4096)
    throw Error("async_limit", "message or state exceeds 4096 encoded bytes");
}
} // namespace

// The mutex serializes mailbox and lifecycle transitions only. A worker
// releases it while waiting for the isolated process. IDs are monotonic
// and tasks stay at stable addresses until all workers have joined.
struct AsyncRun::Impl {
  AsyncPlan plan;
  Type state, response;
  Runner::Prepared code;
  const Time deadline;
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<std::thread> pool;
  std::vector<std::unique_ptr<Task>> tasks;
  std::deque<Task *> ready;
  std::deque<Envelope> output;
  std::string terminal;
  Value failure;
  size_t active = 0, peak = 0, started = 0, completed = 0, cancelled = 0, sent = 0,
         emitted = 0, timeouts = 0, full = 0;
  uint64_t sequence = 0;

  Impl(AsyncPlan plan, Type state, Runner::Prepared code, Value initial)
      : plan(std::move(plan)), state(std::move(state)),
        response(AsyncPlan::interface(this->state).result), code(std::move(code)),
        deadline([this] {
          this->plan.validate();
          return Clock::now() + Ms(this->plan.deadlineMs);
        }()) {
    if (!this->code)
      throw Error("async", "missing worker");
    this->state.validate(initial);
    bounded(initial);
    spawn(0, 0, std::move(initial));
    pool.reserve(this->plan.workers);
    try {
      for (size_t i = 0; i < this->plan.workers; ++i)
        pool.emplace_back([this] { worker(); });
    } catch (const std::system_error &) {
      shutdown();
      throw Error("async", "cannot create scheduling threads");
    }
  }
  ~Impl() { shutdown(); }
  void shutdown() {
    {
      std::unique_lock lock(mutex);
      end("cancelled");
    }
    for (auto &worker : pool)
      if (worker.joinable())
        worker.join();
  }

  Task *find(int64_t id) {
    return id > 0 && static_cast<size_t>(id) <= tasks.size() ? tasks[id - 1].get() : nullptr;
  }
  void resume(Task &task, std::string_view kind, int64_t peer, Value value = {}) {
    if (kind == "timeout")
      ++timeouts;
    if (kind == "full")
      ++full;
    task.event = Object{{"kind", kind},
                        {"peer", peer},
                        {"value", value.isNull() ? task.state : std::move(value)}};
    task.operation.clear();
    task.pending = {};
    task.phase = Phase::Ready;
    task.wake = Time::max();
    ready.push_back(&task);
  }
  size_t spawn(size_t parent, size_t handler, Value initial) {
    auto task = std::make_unique<Task>(tasks.size() + 1, parent, handler, std::move(initial));
    resume(*task, "start", parent);
    tasks.emplace_back(std::move(task));
    return tasks.size();
  }
  void stop(Task &task) {
    if (task.ended())
      return;
    task.stop = true;
    task.phase = Phase::Cancelled;
    task.inbox.clear();
    ++cancelled;
    for (auto &child : tasks)
      if (child->parent == task.id)
        stop(*child);
  }
  void end(std::string status) {
    if (terminal.empty()) {
      terminal = std::move(status);
      for (auto &task : tasks)
        stop(*task);
    }
    changed.notify_all();
  }
  bool settled(const Task &task) const {
    if (task.executing)
      return false;
    for (auto &child : tasks)
      if (child->parent == task.id && !settled(*child))
        return false;
    return true;
  }
  bool finished() const { return !terminal.empty() && !active; }

  void wait(Task &task, Time now) {
    auto &op = task.operation;
    auto peer = task.peer;
    if (task.wake <= now) {
      resume(task, op == "sleep" ? "timer" : "timeout", peer);
      return;
    }
    if (op == "join" || op == "cancel") {
      bool pending = false;
      for (auto &ptr : tasks) {
        auto &child = *ptr;
        if (child.parent != task.id || child.joined || (peer && find(peer) != &child))
          continue;
        pending = true;
        if (child.ended() && settled(child)) {
          child.joined = true;
          resume(task, child.phase == Phase::Done ? "joined" : "cancelled", child.id,
                 std::move(child.result));
          return;
        }
      }
      if (!pending)
        resume(task, "closed", peer);
    } else if (op == "send") {
      auto *target = find(peer);
      if (!target || target->ended())
        resume(task, "closed", peer);
      else if (target->inbox.size() < plan.mailbox) {
        target->inbox.push_back({task.id, std::move(task.pending)});
        ++sent;
        resume(task, "sent", peer);
      } else if (task.wake == Time::max())
        resume(task, "full", peer);
    } else if (op == "receive") {
      auto message = std::ranges::find_if(
          task.inbox, [&](auto &m) { return peer == -1 || int64_t(m.sender) == peer; });
      if (message != task.inbox.end()) {
        auto item = std::move(*message);
        task.inbox.erase(message);
        resume(task, "message", item.sender, std::move(item.value));
      } else if (peer > 0 && (!find(peer) || find(peer)->ended()))
        resume(task, "closed", peer);
    } else if (op == "emit" && output.size() < plan.mailbox) {
      output.push_back({task.id, std::move(task.pending)});
      ++emitted;
      resume(task, "emitted", 0);
    }
  }

  // At least one task becomes ready on every repeated pass. No user
  // function or external effect runs while computing this closure.
  Time pump(Time now) {
    if (terminal.empty() && now >= deadline)
      end("timeout");
    size_t before;
    auto next = deadline;
    do {
      before = ready.size();
      for (auto &task : tasks)
        if (task->phase == Phase::Waiting) {
          wait(*task, now);
          next = std::min(next, task->wake);
        }
    } while (ready.size() != before);
    return next;
  }

  void transition(Task &task, const Value &reply, Time now) {
    response.validate(reply);
    auto &action = reply.at("action");
    auto &kind = action.at("kind").string();
    auto peer = action.at("peer").integer();
    auto duration = action.at("timeout_ms").unsignedInteger();
    if (duration > 60000 || (duration && kind != "join" && kind != "receive" &&
                             kind != "send" && kind != "sleep" && kind != "emit"))
      throw Error("async_action", "unexpected or excessive timeout");
    if (peer < (kind == "receive" ? -1 : 0) ||
        (peer && (kind == "done" || kind == "yield" || kind == "sleep" || kind == "emit")))
      throw Error("async_action", "invalid task selector");
    auto &value = action.at("value");
    bounded(reply.at("state"));
    bounded(value);
    task.state = reply.at("state");
    if (kind == "done") {
      task.phase = Phase::Done;
      task.result = value;
      ++completed;
      task.inbox.clear();
      for (auto &child : tasks)
        if (child->parent == task.id)
          stop(*child);
      if (!task.parent)
        end("done");
      return;
    }
    if (kind == "spawn") {
      if (static_cast<size_t>(peer) >= plan.handlers.size())
        throw Error("async_action", "unknown handler index");
      if (tasks.size() == plan.tasks)
        resume(task, "full", peer);
      else
        resume(task, "spawned", spawn(task.id, peer, value));
      return;
    }
    if (kind == "yield") {
      resume(task, "yielded", 0);
      return;
    }
    if (kind == "cancel") {
      auto *child = find(peer);
      if (!child || child->parent != task.id || child->ended()) {
        resume(task, "closed", peer);
        return;
      }
      stop(*child);
    }
    task.phase = Phase::Waiting;
    task.operation = kind;
    task.peer = peer;
    task.pending = value;
    task.wake = duration || kind == "sleep" ? now + Ms(duration) : Time::max();
  }

  void fail(const Error &error, size_t id) {
    Object data{{"code", error.code}, {"message", error.what()}, {"task", id}};
    if (!error.node.empty())
      data["node"] = error.node;
    if (error.location)
      data["location"] = Object{{"field", error.location->field},
                                {"path", error.location->path},
                                {"operation", error.location->operation}};
    failure = std::move(data);
    end(error.code == "timeout" ? "timeout" : "failed");
  }

  void worker() {
    std::unique_lock lock(mutex);
    while (true) {
      auto wake = pump(Clock::now());
      if (!terminal.empty())
        return;
      if (ready.empty()) {
        changed.wait_until(lock, wake);
        continue;
      }
      Task &task = *ready.front();
      ready.pop_front();
      if (task.phase != Phase::Ready)
        continue;
      if (started == plan.steps) {
        fail(Error("async_limit", "step budget exhausted"), task.id);
        return;
      }
      ++started;
      ++active;
      peak = std::max(peak, active);
      task.executing = true;
      task.phase = Phase::Running;
      auto handler = plan.handlers[task.handler];
      Array arguments{std::move(task.event), task.state};
      lock.unlock();
      Value reply;
      std::optional<Error> fault;
      try {
        reply = code(handler, arguments, deadline, task.stop);
      } catch (const Error &error) {
        fault.emplace(error);
      } catch (const std::exception &error) {
        fault.emplace("worker", error.what());
      }
      lock.lock();
      --active;
      task.executing = false;
      auto now = Clock::now();
      pump(now);
      if (terminal.empty() && !task.stop) {
        if (fault)
          fail(*fault, task.id);
        else {
          try {
            transition(task, reply, now);
          } catch (const Error &error) {
            fail(error, task.id);
          }
        }
      }
      pump(now);
      changed.notify_all();
    }
  }

  void expect(uint64_t expected) const {
    if (expected != sequence)
      throw Error("conflict", "stale async sequence");
  }
  Object status() const {
    Object result{{"sequence", sequence},
                  {"terminal", finished()},
                  {"status", terminal.empty()
                                 ? (ready.empty() && !active ? "waiting" : "running")
                                 : (active ? "draining" : terminal)},
                  {"available", output.size()},
                  {"tasks", tasks.size()},
                  {"steps", started},
                  {"workers_active", active},
                  {"peak_workers", peak},
                  {"completed", completed},
                  {"cancelled", cancelled},
                  {"sent", sent},
                  {"emitted", emitted},
                  {"timeouts", timeouts},
                  {"full", full}};
    if (finished()) {
      if (terminal == "done")
        result["result"] = tasks.front()->result;
      if (!failure.isNull())
        result["diagnostic"] = failure;
    }
    return result;
  }

  Object drain(size_t limit) {
    Array events;
    while (!output.empty() && events.size() < limit) {
      auto &item = output.front();
      events.emplace_back(Object{{"task", item.sender}, {"value", std::move(item.value)}});
      output.pop_front();
    }
    ++sequence;
    pump(Clock::now());
    changed.notify_all();
    auto result = status();
    result["events"] = std::move(events);
    return result;
  }
};

AsyncRun::AsyncRun(AsyncPlan plan, Type stateType, Runner::Prepared code, Value initial)
    : impl(std::make_unique<Impl>(std::move(plan), std::move(stateType), std::move(code),
                                  std::move(initial))) {}
AsyncRun::~AsyncRun() = default;

Object AsyncRun::poll(uint64_t sequence, size_t waitMs, size_t limit) {
  if (waitMs > 10000 || !limit || limit > 100)
    throw Error("range", "expected wait_ms 0..10000 and limit 1..100");
  std::unique_lock lock(impl->mutex);
  impl->expect(sequence);
  impl->changed.wait_for(lock, Ms(waitMs),
                         [&] { return impl->finished() || !impl->output.empty(); });
  impl->expect(sequence);
  return impl->drain(limit);
}
Object AsyncRun::send(uint64_t sequence, const Value &value) {
  impl->state.validate(value);
  bounded(value);
  std::unique_lock lock(impl->mutex);
  impl->expect(sequence);
  auto now = Clock::now();
  impl->pump(now);
  auto &root = *impl->tasks.front();
  bool accepted = impl->terminal.empty() && root.inbox.size() < impl->plan.mailbox;
  if (accepted) {
    root.inbox.push_back({0, value});
    ++impl->sequence;
    ++impl->sent;
    impl->pump(now);
    impl->changed.notify_all();
  }
  auto result = impl->status();
  result["accepted"] = accepted;
  return result;
}
Object AsyncRun::status() {
  std::unique_lock lock(impl->mutex);
  return impl->status();
}
Object AsyncRun::cancel(uint64_t sequence) {
  std::unique_lock lock(impl->mutex);
  impl->expect(sequence);
  impl->end("cancelled");
  impl->changed.wait(lock, [&] { return impl->finished(); });
  return impl->drain(AsyncPlan::MaxMessages);
}
} // namespace graphc
