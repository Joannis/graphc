#include "graphc/Runtime/Async.h"
#include <future>
#include <gtest/gtest.h>
#include <thread>

namespace graphc::test {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
const auto parent = NodeID::named("async/parent"), leaf = NodeID::named("async/leaf");
const AsyncPlan schedule{{parent, leaf}, 2, 4, 2, 20, 5000};
Value action(std::string_view kind, int64_t peer = 0, int64_t value = 0) {
  return Object{
      {"state", 0},
      {"action",
       Object{{"kind", kind}, {"peer", peer}, {"value", value}, {"timeout_ms", 0}}}};
}

TEST(AsyncRuntime, JoinCancellationWaitsForOutstandingWorkAndDiscardsLateResult) {
  std::promise<void> dispatched;
  auto started = dispatched.get_future();
  std::atomic<bool> cleaned = false;
  AsyncRun run(
      schedule, Type::I64,
      [&](NodeID id, const Array &args, auto until,
          const std::atomic<bool> &cancel) -> Value {
        if (id == leaf) {
          dispatched.set_value();
          while (!cancel && Clock::now() < until)
            std::this_thread::yield();
          cleaned = cancel.load();
          return action("done", 0, 1234);
        }
        auto &event = args.front().at("kind");
        if (event == "start")
          return action("spawn", 1);
        if (event == "spawned") {
          if (started.wait_for(2s) != std::future_status::ready)
            throw Error("serial", "child and parent failed to overlap");
          return action("cancel", args.front().at("peer").integer());
        }
        if (event != "cancelled" || !cleaned)
          throw Error("reap", "parent resumed before cancellation completed");
        return action("done", 0, 42);
      },
      0);
  auto report = run.poll(0, 6000, 1);
  EXPECT_EQ(report.at("status"), "done");
  EXPECT_EQ(report.at("peak_workers"), 2);
  EXPECT_EQ(report.at("result"), 42);
  EXPECT_EQ(report.at("cancelled"), 1);
  EXPECT_EQ(report.at("workers_active"), 0);
}

TEST(AsyncRuntime, DestructionStopsEveryExecutingTaskBeforeReturning) {
  std::promise<void> dispatched;
  auto started = dispatched.get_future();
  std::atomic<bool> cleaned = false;
  {
    AsyncRun run(
        schedule, Type::I64,
        [&](NodeID, const Array &, auto deadline, const std::atomic<bool> &cancel) {
          dispatched.set_value();
          while (!cancel && Clock::now() < deadline)
            std::this_thread::yield();
          cleaned = cancel.load();
          return action("done");
        },
        0);
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);
  }
  EXPECT_TRUE(cleaned);
}

TEST(AsyncRuntime, InvalidWorkerReplyAndInvalidPlanAreRecoverable) {
  Runner::Prepared bad = [](NodeID, const Array &, auto, const std::atomic<bool> &) -> Value {
    return action("unknown");
  };
  auto malformed = schedule;
  malformed.workers = 0;
  EXPECT_THROW(AsyncRun(malformed, Type::I64, bad, 0), Error);
  EXPECT_THROW(AsyncRun(schedule, Type::I64, bad, true), Error);
  AsyncRun run(schedule, Type::I64, bad, 0);
  auto result = run.poll(0, 5000, 4);
  EXPECT_EQ(result.at("status"), "failed");
  EXPECT_TRUE(result.contains("diagnostic"));
  EXPECT_FALSE(result.contains("result"));
  EXPECT_THROW(run.cancel(0), Error);
  EXPECT_EQ(run.cancel(1).at("workers_active"), 0);
}
} // namespace
} // namespace graphc::test
