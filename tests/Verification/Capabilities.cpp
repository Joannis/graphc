#include "../../lib/Verification/Sampling.h"
#include "graphc/API/JSON.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/SMT.h"
#include <algorithm>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER, std::chrono::seconds(15)};
const auto read = NodeID::named("external.read"), caller = NodeID::named("external.caller"),
           unit = NodeID::named("external.test"), spec = NodeID::named("external.contract"),
           layout = NodeID::named("external.layout"),
           module = NodeID::named("external.module");
const Value arg = Array{"arg", 0}, body = Array{"external", "host.read", arg},
            call = Array{"call", read.str(), arg};
constexpr auto I = Type::I64;
const CallInterface unary{{I}, I};
const Signature sig{{I}, I, {}, {{"host.read", unary}}};

Value row(size_t index, std::string name, Array args, Value result) {
  return Object{{"case", index},
                {"name", std::move(name)},
                {"args", std::move(args)},
                {"result", std::move(result)}};
}
Value recording(const Signature &signature, Array rows) {
  return Object{{"format", ReplayFormat},
                {"capabilities", capabilityTable(signature.capabilities)},
                {"calls", std::move(rows)}};
}

TEST(External, DeclarationsAffectEffectsABIExportsAndCallerAuthorization) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(read, sig, body));
  tx.put(makeFunction(caller, sig, call));
  tx.put(Module{{{"entry", {caller, sig}}}, "entry"}.node(module));
  auto snapshot = tx.commit();
  Engine checked(store, snapshot);
  registerVerification(checked, Target::native(), runner);
  EXPECT_TRUE(verify(checked).ok());
  auto typed = Function::deserialize(checked.run("type_check", read).bytes);
  EXPECT_EQ(typed.sig, sig);
  EXPECT_TRUE(typed.sig.framed());
  EXPECT_EQ(typed.body.op, Op::External);
  EXPECT_EQ(typed.body.capability, "host.read");
  EXPECT_EQ(publicExports(checked).resolve({}), caller);
  auto edit = store.begin();
  Signature other = sig;
  other.capabilities.emplace("host.log", unary);
  edit.put(makeFunction(read, other, body));
  auto draft = edit.preview();
  for (auto facet : {DependencyKind::ABI, DependencyKind::Contract, DependencyKind::Effect})
    EXPECT_NE(draft.at(read).fingerprint(facet), snapshot.at(read).fingerprint(facet));
  EXPECT_THROW(authorize(snapshot, draft, Access::Implementation), Error);
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, draft, mode);
    registerVerification(engine, Target::native(), runner);
    EXPECT_THROW(engine.run("type_check", caller), Error);
    EXPECT_FALSE(verify(engine).ok());
  }
  edit.put(makeFunction(caller, other, call));
  Engine changed(store, edit.preview());
  registerVerification(changed, Target::native(), runner);
  EXPECT_THROW(publicExports(changed), Error);
  auto wrong = sig;
  wrong.capabilities.at("host.read").parameters = {Type::U64};
  edit.put(makeFunction(read, sig, body));
  edit.put(makeFunction(caller, wrong, call));
  Engine mismatch(store, edit.preview());
  registerVerification(mismatch, Target::native(), runner);
  EXPECT_THROW(mismatch.run("type_check", caller), Error);
}

TEST(External, SharedLayoutChangeInvalidatesCalleeAndCallsEvenAtEqualWidths) {
  Store store(":memory:");
  auto tx = store.begin();
  auto change = [&](Type type) {
    auto updated = sig;
    updated.capabilities.at("host.read").result = type;
    return updated;
  };
  auto payload = sig.description();
  payload["capabilities"] =
      Object{{"host.read", Object{{"params", Array{"i64"}}, {"result", typeRef(layout)}}}};
  payload["body"] = Array{"let", body, arg};
  tx.put(makeType(layout, Type::U32));
  tx.put(functionNode(read, payload));
  tx.put(makeFunction(caller, change(Type::U32), call));
  // Exercise the carried-function index. The only layout edge is inside
  // the capability descriptor, and the caller has no direct layout edge.
  for (int i = 0; i < 1024; ++i)
    tx.put(makeFunction(NodeID::named("unrelated" + std::to_string(i)), {{}, I}, i));
  auto before = tx.commit();
  EXPECT_EQ(before.at(read).dependencies,
            (std::vector<Dependency>{{layout, DependencyKind::Layout}}));
  Engine original(store, before);
  registerVerification(original, Target::native(), runner);
  EXPECT_TRUE(verify(original).ok());
  auto oldObject = original.run("compile", read).bytes;
  auto edit = store.begin();
  edit.put(makeType(layout, Type::I32));
  auto changed = edit.preview();
  EXPECT_EQ(changed.at(read).revision, before.at(read).revision);
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine invalid(store, changed, mode);
    registerVerification(invalid, Target::native(), runner);
    EXPECT_FALSE(verify(invalid).ok());
    EXPECT_EQ(invalid.events("type_checks_carried"),
              mode == CacheMode::Persistent ? 1024u : 0u);
    EXPECT_THROW(invalid.run("type_check", caller), Error);
    EXPECT_NE(invalid.run("compile", read).bytes, oldObject);
  }
  edit.put(makeFunction(caller, change(Type::I32), call));
  auto fixed = edit.commit();
  Engine warm(store, fixed), fresh(store, fixed, CacheMode::Disabled);
  for (auto *engine : {&warm, &fresh}) {
    registerVerification(*engine, Target::native(), runner);
    EXPECT_TRUE(verify(*engine).ok());
  }
  for (auto id : {read, caller})
    EXPECT_EQ(warm.run("compile", id).bytes, fresh.run("compile", id).bytes);
}

TEST(External, RejectsInvalidCallsNamesFieldsAndPredicateEffects) {
  Store store(":memory:");
  auto tx = store.begin();
  auto reject = [&](Object payload) {
    tx.put(functionNode(read, payload));
    Engine e(store, tx.preview());
    registerSemantics(e);
    EXPECT_THROW(e.run("type_check", read), Error) << json(payload);
  };
  auto payload = sig.description();
  for (auto &expr :
       Array{Array{"external"}, Array{"external", "other", arg}, Array{"external", true, arg},
             Array{"external", "host.read"}, Array{"external", "host.read", arg, arg},
             Array{"external", "host.read", true}}) {
    payload["body"] = expr;
    reject(payload);
  }
  payload["body"] = body;
  for (auto &bad : Array{Array{}, Object{}, Object{{"bad.name!", unary.value()}},
                         Object{{"host.read", sig.description()}}}) {
    payload["capabilities"] = bad;
    reject(payload);
  }
  Object huge;
  for (size_t i = 0; i <= MaxCapabilities; ++i)
    huge["x" + std::to_string(i)] = unary.value();
  payload["capabilities"] = huge;
  reject(payload);
  payload.erase("capabilities");
  reject(payload);
  auto predicate = Array{"eq", body, 1};
  EXPECT_THROW(checkPredicate(predicate, sig, true), Error);
  EXPECT_THROW(checkPredicate(predicate, sig, false), Error);
  EXPECT_THROW(checkPostcondition(predicate, sig), Error);
  tx.put(makeFunction(read, sig, body));
  tx.put(makeContract(spec, read, true, true));
  Engine e(store, tx.commit());
  registerVerification(e, Target::native(), runner);
  EXPECT_THROW(smtObligation(e, spec), Error);
  auto report = verify(e);
  ASSERT_FALSE(report.ok());
  ASSERT_EQ(report.evidence.size(), 1u);
  EXPECT_EQ(report.evidence.front().status, Status::Unsupported);
  EXPECT_EQ(e.events("solver_check"), 0u);
  EXPECT_EQ(e.events("external_call"), 0u);
}

TEST(External, OnlyRecordingsEnterTestEvidenceAndChangesMatchFreshVerification) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(read, sig, body));
  tx.put(makeFunction(caller, sig, call));
  auto test = [](int arg, int result) {
    auto replay = recording(sig, {row(0, "host.read", {arg}, result)});
    return makeTest(unit, caller, {1}, 42, Object{}, TestSuite::Integration, nullptr, nullptr,
                    &replay);
  };
  tx.put(test(1, 42));
  auto before = tx.commit();
  auto run = [&](Engine &engine, bool ok, size_t count) {
    registerVerification(engine, Target::native(), runner);
    auto report = verify(engine);
    EXPECT_EQ(report.ok(), ok) << json(report.value(engine, true));
    EXPECT_EQ(engine.events("external_call"), 0u);
    EXPECT_EQ(engine.events("external_replayed"), count);
    return report.evidence.at(0);
  };
  Engine cold(store, before);
  auto pass = run(cold, true, 1);
  EXPECT_EQ(pass.details.at("replay"), replayIdentity(before.at(unit).payload.at("replay")));
  Engine warm(store, before);
  EXPECT_EQ(run(warm, true, 0).value(), pass.value());
  EXPECT_EQ(warm.events("test_execution"), 0u);
  EXPECT_EQ(warm.events("jit_link"), 0u);
  for (bool changeArgs : {false, true}) {
    auto edit = store.begin();
    edit.put(changeArgs ? test(2, 42) : test(1, 43));
    auto snapshot = edit.commit();
    Engine update(store, snapshot), fresh(store, snapshot, CacheMode::Disabled);
    auto failed = run(update, false, !changeArgs);
    EXPECT_EQ(update.stats("compile").executions, 0u);
    EXPECT_EQ(update.events("test_execution"), 1u);
    EXPECT_EQ(failed.status, Status::Failed);
    EXPECT_NE(failed.key, pass.key);
    EXPECT_EQ(run(fresh, false, !changeArgs).value(), failed.value());
    if (changeArgs) {
      auto &diagnostic = failed.details.at("diagnostic");
      EXPECT_EQ(diagnostic.at("error").string(), "replay_mismatch");
      EXPECT_EQ(diagnostic.at("node").string(), read.str());
      EXPECT_EQ(diagnostic.at("location").at("operation").string(), "external");
    }
  }
  auto restore = store.begin();
  restore.put(test(1, 42));
  Engine restored(store, restore.commit());
  EXPECT_EQ(run(restored, true, 0).value(), pass.value());
}

TEST(External, CollectionsShareOnlyInlineElementsWithRecordedCalls) {
  Store store(":memory:");
  auto tx = store.begin();
  const Effects effects{.output = true, .memory = true};
  Signature buffer{{Type::bytes()}, Type::bytes(), effects, {{"host.read", unary}}};
  Value local = Array{"local", 0};
  Value request = Array{"external", "host.read", Array{"at", local, 0}};
  Value write = Array{"mut", arg, Array{"push", local, request}};
  Value finish = Array{"let", Array{"emit_bytes", arg}, Array{"move", arg}};
  tx.put(makeFunction(read, buffer, Array{"let", write, finish}));
  auto snapshot = tx.commit();
  auto tape =
      recording(buffer, {row(0, "host.read", {65}, 66), row(1, "host.read", {67}, 68)});
  std::vector<Array> cases{{Object{{"hex", "41"}}}, {Object{{"hex", "43"}}}};
  for (auto level : {0, 2}) {
    Engine engine(store, snapshot);
    registerCompiler(engine, Target::native(level));
    Runner worker = runner;
    worker.memoryBytes = 50;
    std::vector<std::string> output;
    std::vector<MemoryReport> reports;
    Value recorded;
    auto values = worker.executeMany(engine, read, cases, nullptr, nullptr, &output, nullptr,
                                     {.replay = &tape, .recording = &recorded}, &reports);
    EXPECT_TRUE(recorded.isNull());
    EXPECT_EQ(values, (Array{Object{{"hex", "4142"}}, Object{{"hex", "4344"}}}));
    EXPECT_EQ(output, (std::vector<std::string>{"AB", "CD"}));
    ASSERT_EQ(reports.size(), 2u);
    for (const auto &report : reports) {
      EXPECT_EQ(report.peak, 50u);
      EXPECT_EQ(report.allocations, 1u);
    }
    EXPECT_EQ(engine.events("external_replayed"), 2u);
    EXPECT_EQ(engine.events("external_call"), 0u);
  }
}

TEST(External, OrderedNestedCallsInLoopsPreserveLazyBranchesAndBatchIsolation) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature nested{{I}, I, {}, {{"next", {{}, I}}, {"add", {{I, I}, I}}}};
  Value next = Array{"external", "next"};
  Value step = Array{"external", "add", Array{"local", 0}, next};
  tx.put(makeFunction(
      read, nested, Array{"if", Array{"eq", arg, 0}, 42, Array{"fold", 256, arg, 0, step}}));
  auto snapshot = tx.commit();
  Array records{row(1, "next", {}, 5), row(1, "add", {0, 5}, 5),
                row(1, "next", {}, 7), row(1, "add", {5, 7}, 12),
                row(2, "next", {}, 9), row(2, "add", {0, 9}, 9)};
  std::vector<Array> cases{{0}, {2}, {1}};
  for (auto level : {0, 2}) {
    Engine engine(store, snapshot);
    registerCompiler(engine, Target::native(level));
    auto run = [&](Array entries) {
      auto input = recording(nested, std::move(entries));
      return runner.executeMany(engine, read, cases, nullptr, nullptr, nullptr, nullptr,
                                {.replay = &input});
    };
    EXPECT_THROW(runner.execute(engine, read, {0}), Error);
    EXPECT_EQ(run(records), (Array{42, 12, 9}));
    auto wrong = records;
    std::swap(wrong[0], wrong[1]);
    EXPECT_THROW(run(wrong), GuardFailure);
    wrong = records;
    std::get<Object>(wrong[0].data)["case"] = 0;
    EXPECT_THROW(run(wrong), GuardFailure);
    wrong = records;
    wrong.push_back(row(2, "next", {}, 10));
    EXPECT_THROW(run(wrong), GuardFailure);
    wrong = records;
    wrong.pop_back();
    try {
      run(wrong);
      FAIL();
    } catch (const GuardFailure &failure) {
      EXPECT_EQ(failure.index, 2u);
      ASSERT_TRUE(failure.location);
      EXPECT_EQ(failure.location->path, "/3/4");
    }
    auto ir = engine.run("llvm_ir", read).bytes;
    EXPECT_NE(ir.find("graphc_external"), std::string::npos);
    EXPECT_EQ(ir.find("@next("), std::string::npos);
    EXPECT_EQ(ir.find("@add("), std::string::npos);

    auto single = [&](int iterations, const Value &tape) {
      return runner.execute(engine, read, {iterations}, nullptr, nullptr, nullptr, nullptr,
                            {.replay = &tape});
    };
    EXPECT_EQ(single(0, recording(nested, {})), 42);
    Array full;
    for (int i = 0; i < 128; ++i) {
      full.push_back(row(0, "next", {}, 1));
      full.push_back(row(0, "add", {i, 1}, i + 1));
    }
    auto tape = recording(nested, std::move(full));
    EXPECT_EQ(single(128, tape), 128);
    try {
      single(129, tape);
      FAIL() << "the 257th call should exceed the total budget";
    } catch (const GuardFailure &failure) {
      EXPECT_EQ(failure.code, "capability_limit");
      ASSERT_TRUE(failure.location);
      EXPECT_EQ(failure.location->path, "/3/4/3");
    }
  }
}

TEST(External, WideFramesPreserveDomainValuesAndWithholdOutputOnMismatch) {
  Store store(":memory:");
  auto tx = store.begin();
  auto type = Type::record({{"count", Type::U64},
                            {"enabled", Type::Bool},
                            {"items", Type::vector(Type::F32, 54)},
                            {"label", Type::string(6)}});
  ASSERT_EQ(type.width(), MaxSlots);
  Value value = Object{{"count", UINT64_MAX},
                       {"enabled", true},
                       {"items", Array{1.25, -5.5}},
                       {"label", "café"}};
  Signature full{{type}, type, {true, true}, {{"echo", {{type}, type}}}};
  tx.put(makeFunction(
      read, full,
      Array{"let", Array{"emit", Array{"byte", 0}}, Array{"external", "echo", arg}}));
  Engine engine(store, tx.commit());
  registerCompiler(engine, Target::native(2));
  Input input("A");
  std::string output("sentinel");
  auto replay = recording(full, {});
  auto run = [&] {
    return runner.execute(engine, read, {value}, nullptr, &input, &output, nullptr,
                          {.replay = &replay});
  };
  EXPECT_THROW(run(), GuardFailure);
  EXPECT_EQ(output, "sentinel");
  replay = recording(full, {row(0, "echo", {value}, value)});
  EXPECT_EQ(run(), value);
  EXPECT_EQ(output, "A");
  auto extra = row(0, "echo", {value}, value);
  replay = recording(full, {extra, extra});
  output = "untouched";
  EXPECT_THROW(run(), GuardFailure);
  EXPECT_EQ(output, "untouched");
}

TEST(External, GeneratedCasesRequireReplayAndDoNotInflateWarmExecutionCounts) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(read, sig, body));
  Array rows;
  auto cases = detail::samples(sig, 19, 256);
  for (size_t i = 0; i < cases.size(); ++i)
    rows.push_back(row(i, "host.read", cases[i], cases[i][0]));
  auto replay = recording(sig, rows);
  auto predicate = Array{"eq", arg, Array{"result"}};
  tx.put(makePropertyTest(unit, read, 19, 256, predicate, Object{}, nullptr, &replay));
  tx.put(makeFuzzTest(spec, read, 19, 256, Object{}, nullptr, &replay));
  auto snapshot = tx.commit();
  for (auto [mode, count] : {std::pair{CacheMode::Persistent, 2u},
                             {CacheMode::Persistent, 0u},
                             {CacheMode::Disabled, 2u}}) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(), runner);
    auto report = verify(engine, Policy::Default, 2);
    ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
    EXPECT_EQ(engine.events("test_execution"), count);
    EXPECT_EQ(engine.events("external_replayed"), 256 * count);
    EXPECT_EQ(engine.events("external_call"), 0u);
    EXPECT_EQ(engine.events("test_case"), 256 * count);
  }
  Engine inspect(store, snapshot, CacheMode::Inspect);
  registerVerification(inspect, Target::native(), runner);
  auto record = inspect.explain("run_test", unit).record;
  ASSERT_TRUE(record && record->current());
  Value implementation = Array{"facet", read.str(), name(DependencyKind::Implementation),
                               snapshot.at(read).revision.hex()};
  EXPECT_EQ(std::count(record->trace.begin(), record->trace.end(), implementation), 1);
  EXPECT_THROW(checkTest(unit, makeFuzzTest(unit, read, 19, 256).payload, sig), Error);
  EXPECT_THROW(checkTest(unit, snapshot.at(unit).payload, (Signature{{I}, I})), Error);
}

} // namespace
} // namespace graphc::test
