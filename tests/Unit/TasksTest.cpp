#include "../../tools/graph-runner/Tasks.h"
#include "../../lib/Runtime/Reply.h"
#include "../../lib/Verification/Analysis.h"
#include "../../lib/Verification/TaskValidation.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Verification.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

namespace graphc::test {
namespace {
constexpr auto I = Type::I64;
const NodeID entry = NodeID::named("tasks.main"), leaf = NodeID::named("tasks.leaf"),
             join = NodeID::named("tasks.join"), other = NodeID::named("tasks.caller");
const Signature unary{{I}, I}, binary{{I, I}, I};
const Value x = Array{"arg", 0}, y = Array{"arg", 1};
Object declaration() {
  Array spawn;
  for (auto *name : {"one", "two"})
    spawn.emplace_back(Object{{"channel", name}, {"call", leaf.str()}, {"args", Array{x}}});
  return {
      {"format", TaskFormat},
      {"workers", 2},
      {"deadline_ms", 5000},
      {"spawn", spawn},
      {"join", Object{{"call", join.str()},
                      {"args", Array{Array{"channel", "one"}, Array{"channel", "two"}}}}}};
}
Node group(Object tasks, Signature sig = unary) {
  auto fields = sig.description();
  fields["tasks"] = std::move(tasks);
  return functionNode(entry, fields);
}

TEST(TaskGroup, VerifyTheExactExpansionAndCompileUniformChildFrames) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(leaf, unary, x));
  tx.put(makeFunction(join, binary, Array{"add", x, y}));
  auto node = group(declaration());
  tx.put(node);
  auto law = NodeID::named("task.law"), base = NodeID::named("leaf.law"),
       sum = NodeID::named("sum.law");
  Value r = Array{"result"};
  tx.put(makeContract(base, leaf, true, Array{"eq", r, x}));
  tx.put(makeContract(sum, join, true, Array{"eq", r, Array{"add", x, y}}));
  tx.put(makeContract(law, entry, true, Array{"eq", r, Array{"mul", x, 2}}, {base, sum}));
  auto view = tx.commit();
  Engine checked(store, view);
  registerVerification(checked, Target::native(), Runner{GRAPHC_RUNNER});
  auto proof = checkObligation(checked, law);
  ASSERT_EQ(proof.status, Status::Proven);
  EXPECT_EQ(proof.details.at("depth_bound"), Value(2));
  auto mlir = checked.run("mlir", entry).bytes;
  for (auto callee : {leaf, join})
    EXPECT_NE(mlir.find(taskSymbol(entry, callee)), std::string::npos);
  EXPECT_EQ(mlir.find(entrySymbol(entry)), std::string::npos);
  auto units = compileUnits(checked, entry);
  EXPECT_THROW(cHeader(view, units), Error);
  EXPECT_EQ(Runner{GRAPHC_RUNNER}.execute(checked, entry, Array{15}), Value(30));
  // A raw graph import cannot pair a valid body with a different plan.
  auto edit = store.begin();
  auto fields = node.payload.object();
  fields["body"] = 0;
  edit.put(Node(entry, NodeKind::Function, fields, {}));
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine bad(store, edit.preview(), mode);
    registerSemantics(bad);
    EXPECT_THROW(bad.run("type_check", entry), Error);
  }
  auto tasks = declaration();
  tasks["deadline_ms"] = 42;
  edit.put(group(tasks));
  EXPECT_THROW(authorize(view, edit.preview(), Access::Implementation), Error);
}

TEST(TaskGroup, AnEntryCannotMasqueradeAsAnOrdinaryPureCalleeOrExport) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(leaf, unary, x));
  tx.put(makeFunction(join, binary, Array{"add", x, y}));
  tx.put(makeFunction(entry, unary, x));
  tx.put(makeFunction(other, unary, Array{"call", entry.str(), x}));
  auto module = NodeID::named("tasks.module");
  tx.put(Module{{{"entry", {entry, unary}}}, "entry"}.node(module));
  Engine first(store, tx.commit());
  registerSemantics(first);
  EXPECT_NO_THROW(first.run("type_check", other));
  EXPECT_NO_THROW(publicExports(first));
  auto edit = store.begin();
  edit.put(group(declaration()));
  auto changed = edit.preview();
  EXPECT_THROW(publicExports(changed), Error);
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine invalid(store, changed, mode);
    registerSemantics(invalid);
    EXPECT_NO_THROW(invalid.run("type_check", entry));
    EXPECT_THROW(invalid.run("type_check", other), Error);
    EXPECT_THROW(publicExports(invalid), Error);
  }
}

TEST(TaskGroup, TranslationChecksChannelWiringAndEveryCompiledTaskEntry) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(leaf, unary, x));
  tx.put(makeFunction(join, binary, Array{"sub", x, y}));
  tx.put(group(declaration()));
  auto view = tx.commit();
  auto target = Target::native();
  Engine checked(store, view);
  registerSemantics(checked);
  auto fn = Function::deserialize(checked.run("type_check", entry).bytes);
  auto schedule = taskSchedule(view, entry).object();
  EXPECT_NO_THROW(detail::validateTaskSchedule(fn, declaration(), schedule));
  auto steps = schedule.at("steps").array();
  auto last = steps.back().object();
  auto args = last.at("args").array();
  std::swap(args[0], args[1]);
  last["args"] = args;
  steps.back() = last;
  schedule["steps"] = steps;
  EXPECT_THROW(detail::validateTaskSchedule(fn, declaration(), schedule), Error);
  for (bool object : {false, true}) {
    Engine engine(store, view);
    registerSemantics(engine);
    auto corrupt = [&](std::string &ir) {
      // Only the scheduler entry is faulty. Leave the sequential graph
      // implementation and the task's ordinary entry unchanged.
      auto begin = ir.find("define void @" + taskSymbol(entry, leaf));
      auto at = ir.find("store i64 %5,", begin);
      if (at == std::string::npos)
        throw Error("test", "task entry missing");
      ir.replace(at, std::string("store i64 %5,").size(), "store i64 0,");
    };
    engine.define("llvm_ir", "task_ir", object, [&](Context &ctx, NodeID id, const Value &) {
      auto body = Function::deserialize(ctx.query("type_check", id));
      auto ir = lowerMLIR(materialize(body), id, target);
      if (!object && id == entry)
        corrupt(ir);
      return ir;
    });
    engine.define("compile", "task_object", object,
                  [&](Context &ctx, NodeID id, const Value &) {
                    auto ir = ctx.query("llvm_ir", id);
                    if (object && id == entry)
                      corrupt(ir);
                    return emitObject(ir, id, target);
                  });
    detail::registerTranslation(engine, target, {});
    auto proof =
        decode(engine.run("validate_translation", entry, Object{{"stage", "backend"}}).bytes);
    ASSERT_EQ(proof.at("status"), Value("disproven"));
    EXPECT_EQ(proof.at("failed_stage"), Value(object ? "object" : "llvm_ir"));
    EXPECT_EQ(proof.at("failed_task"), Value(leaf.str()));
    EXPECT_EQ(proof.at("task_counterexample").at("args"), Value(Array{1}));
    EXPECT_EQ(engine.events("jit_link"), 0u);
  }
}

TEST(TaskGroup, RefuseEffectsResourcesAndEqualWidthTypeConfusion) {
  auto tasks = TaskGroup::parse(declaration());
  auto lower = [&](Signature child) {
    return tasks.lower(unary, [&](NodeID id) { return id == leaf ? child : binary; });
  };
  EXPECT_NO_THROW(lower(unary));
  EXPECT_THROW(lower(Signature({I}, Type::U64)), Error);
  EXPECT_THROW(lower(Signature({I}, I, {true})), Error);
  EXPECT_THROW(lower(Signature({I}, I, {false, true})), Error);
  EXPECT_THROW(lower(Signature({I}, I, {false, false, true})), Error);
  EXPECT_THROW(lower(Signature({I}, I, {}, {{"host.peek", {{I}, I}}})), Error);
  auto invalid = declaration();
  invalid["deadline_ms"] = 60001;
  EXPECT_THROW(group(invalid), Error);
}

// Neither producer can finish unless its sibling runs concurrently.
// These are C host fixtures. Generated code is confined to graph-runner.
int rendezvous[2][2];
template <int Index> void exchange(const int64_t *in, int64_t *out) {
  char byte = 1;
  if (write(rendezvous[Index][1], &byte, 1) != 1 ||
      read(rendezvous[1 - Index][0], &byte, 1) != 1)
    _Exit(2);
  out[0] = in[0] + Index;
}
void add(const int64_t *in, int64_t *out) { out[0] = in[0] + in[1]; }
GCTaskPlan plan() {
  auto schedule = TaskGroup::parse(declaration()).lower(unary, [](NodeID id) {
    return id == leaf ? unary : binary;
  });
  auto jobs =
      worker::taskPlan(schedule, entry, 1, 1, 1, [](const std::string &) { return &add; });
  jobs.jobs[0].call = &exchange<0>;
  jobs.jobs[1].call = &exchange<1>;
  return jobs;
}
void noChildren() {
  int status;
  EXPECT_EQ(waitpid(-1, &status, WNOHANG), -1);
  EXPECT_EQ(errno, ECHILD);
}
TEST(TaskRuntime, BothProducersMustOverlapAndEveryChildIsReaped) {
  auto jobs = plan();
  ASSERT_EQ(pipe(rendezvous[0]), 0);
  ASSERT_EQ(pipe(rendezvous[1]), 0);
  int64_t arg = 7;
  GCTaskOutcome value{};
  GCTaskCounters stats{};
  EXPECT_EQ(gc_task_run(&jobs, &arg, nullptr, &value, &stats), GC_TASK_OK);
  EXPECT_EQ(value.result[0], 15);
  EXPECT_EQ(stats.started, 3u);
  EXPECT_EQ(stats.peak, 2u);
  EXPECT_EQ(stats.cancelled, 0u);
  noChildren();
  jobs.workers = 1;
  jobs.deadline_ms = 25;
  EXPECT_EQ(gc_task_run(&jobs, &arg, nullptr, &value, &stats), GC_TASK_TIMEOUT);
  EXPECT_EQ(stats.started, 1u);
  EXPECT_EQ(stats.cancelled, 1u);
  noChildren();
  for (auto &pair : rendezvous)
    for (auto fd : pair)
      close(fd);
}

TEST(TaskRuntime, RejectPartialWritesFailedIsolationAndSignalsBeforeJoin) {
  auto jobs = plan();
  int64_t arg = 123;
  GCTaskOutcome value{};
  GCTaskCounters stats{};
  jobs.jobs[1].call = add;
  jobs.jobs[0].call = [](const int64_t *, int64_t *) {
    _Exit(write(STDOUT_FILENO, "bad", 3) == 3 ? 0 : 2);
  };
  EXPECT_EQ(gc_task_run(&jobs, &arg, nullptr, &value, &stats), GC_TASK_SYSTEM);
  EXPECT_EQ(value.result[0], 0);
  noChildren();
  EXPECT_EQ(gc_task_run(&jobs, &arg, []() { return 0; }, &value, &stats), GC_TASK_ISOLATION);
  noChildren();
  jobs.jobs[0].call = [](const int64_t *, int64_t *) { kill(getpid(), SIGKILL); };
  EXPECT_EQ(gc_task_run(&jobs, &arg, nullptr, &value, &stats), GC_TASK_SYSTEM);
  noChildren();
  jobs.workers = 1;
  jobs.deadline_ms = 50;
  jobs.jobs[0].call = [](const int64_t *, int64_t *) {
    close(STDOUT_FILENO);
    sleep(2);
    _Exit(0);
  };
  EXPECT_EQ(gc_task_run(&jobs, &arg, nullptr, &value, &stats), GC_TASK_TIMEOUT);
  EXPECT_EQ(stats.cancelled, 1u);
  noChildren();
}

TEST(TaskRuntime, CheckEveryInputSliceAndBoundBeforeDispatch) {
  auto valid = plan();
  ASSERT_TRUE(gc_task_validate(&valid));
  auto reject = [&](auto change) {
    auto copy = valid;
    change(copy);
    EXPECT_FALSE(gc_task_validate(&copy));
  };
  reject([](auto &p) { p.count = GC_TASK_JOBS + 1; });
  reject([](auto &p) { p.workers = 0; });
  reject([](auto &p) { p.deadline_ms = 60001; });
  reject([](auto &p) { p.channel_bytes = 8; });
  reject([](auto &p) { p.jobs[0].width = 65; });
  reject([](auto &p) { p.jobs[1].count = 9; });
  reject([](auto &p) { p.jobs[1].args[0].offset = UINT_MAX; });
  reject([](auto &p) { p.jobs[1].args[0].source = 2; });
  reject([](auto &p) { p.jobs[1].error_width = UINT_MAX; });
  reject([](auto &p) { p.jobs[2].args[1].source = 1; });
  reject([](auto &p) { p.jobs[2].args[0].width = 2; });
  reject([](auto &p) { p.jobs[2].args[0].offset = 1; });
  reject([](auto &p) { p.jobs[2].call = nullptr; });
  auto schedule = TaskGroup::parse(declaration())
                      .lower(unary, [](NodeID id) { return id == leaf ? unary : binary; })
                      .object();
  auto decode = [&](size_t cases) {
    return worker::taskPlan(schedule, entry, 1, 1, cases,
                            [](const std::string &) { return &add; });
  };
  EXPECT_THROW(decode(86), Error);
  schedule["workers"] = UINT64_MAX;
  EXPECT_THROW(decode(1), Error);
}

TEST(TaskRuntime, ValidateResultTagsAndPaddingBeforeUnwrappingAChannel) {
  GCTaskPlan jobs{};
  jobs.workers = jobs.count = 2;
  jobs.deadline_ms = 2000;
  jobs.input_width = 4;
  jobs.output_width = 3;
  jobs.channel_bytes = 24;
  jobs.jobs[0] = {
      [](const int64_t *in, int64_t *out) { std::copy_n(in, 4, out); }, 1, 3, 1, {{0, 0, 4}}};
  jobs.jobs[1] = {[](const int64_t *in, int64_t *out) {
                    out[0] = 1;
                    out[1] = in[0];
                  },
                  1,
                  3,
                  0,
                  {{1, 1, 1}}};
  GCTaskOutcome value{};
  GCTaskCounters stats{};
  auto dispatch = [&](std::array<int64_t, 4> words) {
    return gc_task_run(&jobs, words.data(), nullptr, &value, &stats);
  };
  EXPECT_EQ(dispatch({1, 7, 0, 0}), GC_TASK_OK);
  EXPECT_EQ(value.result[1], 7);
  EXPECT_EQ(stats.started, 2u);
  EXPECT_EQ(dispatch({0, 0, 9, 0}), GC_TASK_OK);
  EXPECT_EQ(value.result[2], 9);
  EXPECT_EQ(stats.started, 1u);
  EXPECT_EQ(dispatch({2, 0, 0, 0}), GC_TASK_INVALID);
  EXPECT_EQ(dispatch({1, 7, 8, 0}), GC_TASK_INVALID);
  EXPECT_EQ(dispatch({0, 7, 8, 0}), GC_TASK_INVALID);
  EXPECT_EQ(dispatch({1, 7, 0, 1}), GC_TASK_INVALID);
  EXPECT_EQ(stats.started, 1u);
  EXPECT_EQ(value.result[1], 0);
  noChildren();
}

TEST(WorkerReply, TaskReceiptsAreBoundedAndComplete) {
  auto frame = std::string(protocol::ReplyMagic) + "stamp" + std::string("\0\0\3", 3) +
               std::string(24, 0);
  protocol::TaskReply receipt{3, 2, false};
  auto check = [&](std::string counters) {
    return protocol::parseReply(frame + counters, "stamp", 1, 3, nullptr, nullptr, &receipt);
  };
  auto valid = std::string("\3\2\0", 3);
  EXPECT_EQ(check(valid), (Array{Array{0, 0, 0}}));
  EXPECT_EQ(receipt.parallel, 1u);
  for (size_t i = 0; i != 3; ++i)
    EXPECT_THROW(check(valid.substr(0, i)), Error);
  EXPECT_THROW(check(valid + "z"), Error);
  EXPECT_THROW(check(std::string("\4\2\0", 3)), Error);
  EXPECT_THROW(check(std::string("\3\3\0", 3)), Error);
  EXPECT_THROW(check(std::string("\3\2\1", 3)), Error);
  EXPECT_THROW(check(std::string("\2\2\1", 3)), Error);
  receipt.fallible = true;
  EXPECT_NO_THROW(check(std::string("\2\2\1", 3)));
  EXPECT_EQ(receipt.cancelled, 1u);
  EXPECT_THROW(check(std::string("\2\1\1", 3)), Error);
  receipt.jobs = 2;
  EXPECT_THROW(check(std::string("\2\2\0", 3)), Error);
  receipt.workers = MaxWorkers + 1;
  EXPECT_THROW(check(std::string("\2\1\0", 3)), Error);
}
} // namespace
} // namespace graphc::test
