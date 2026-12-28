#include "../../lib/Verification/Sampling.h"
#include "graphc/API/JSON.h"
#include "graphc/Verification/Equivalence.h"
#include "graphc/Verification/SMT.h"
#include <gtest/gtest.h>
#include <z3++.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("memory.subject"), G = NodeID::named("memory.callee"),
           C = NodeID::named("memory.contract"), D = NodeID::named("memory.other"),
           P = NodeID::named("memory.property"), T = NodeID::named("memory.test");
const Value x = Array{"arg", 0}, y = Array{"arg", 1}, result = Array{"result"},
            local = Array{"local", 0}, length = Array{"length", x};
const Value limit = Array{"memory_limit"}, used = Array{"memory_used"},
            peak = Array{"memory_peak"};
constexpr Effects memory{.memory = true};
constexpr Effects input{.input = true, .memory = true};
const auto view = Type::view(Type::bytes());

void replay(Engine &engine, NodeID obligation, z3::check_result expected,
            std::string_view logic = "QF_AUFBV") {
  auto scripts = smtObligation(engine, obligation);
  EXPECT_EQ(scripts.logic, logic);
  z3::context fresh;
  z3::solver solver(fresh);
  solver.set("timeout", 10000u);
  solver.from_string(scripts.violation.c_str());
  EXPECT_EQ(solver.check(), expected);
}

TEST(MemoryProof, SliceBoundsAndAccessThroughAnImmutableCallee) {
  Store store(":memory:");
  auto tx = store.begin();
  Value start = Array{"slice", x, y, 1};
  Value valid = Array{"and", Array{"ge", y, 0}, Array{"lt", y, length}};
  Value post = Array{"eq", result, Array{"at", x, y}};
  tx.put(makeFunction(G, {{view}, Type::I64, memory}, Array{"at", x, 0}));
  tx.put(makeContract(D, G, Array{"gt", length, 0}, Array{"eq", result, Array{"at", x, 0}}));
  tx.put(
      makeFunction(F, {{view, Type::I64}, Type::I64, memory}, Array{"call", G.str(), start}));
  tx.put(makeContract(C, F, valid, post, {D}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine, Policy::Critical);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  EXPECT_EQ(runner.execute(engine, F, {Object{{"hex", "aa00de"}}, 2}), Value(222));
}

TEST(MemoryProof, ConditionalIndexChecksBothUpdatesAgainstTheWholePrefix) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature sig{{Type::view(Type::vector(Type::I64))}, Type::I64, memory};
  // Keep the earliest maximum. Either the previous witness or the new
  // index must dominate every element in the resulting prefix.
  Value item = Array{"local", 1}, index = Array{"local", 2}, i = Array{"proof_index"};
  auto step = [&](const char *op) {
    Value keep = Array{op, Array{"at", x, local}, item};
    return Array{"each", x, 0, Array{"if", keep, local, index}};
  };
  auto maximum = [&](Value pos, Value count) {
    Value bounds =
        Array{"and", Array{"ge", pos, 0}, Array{"le", pos, Array{"sub", count, 1}}};
    Value valid = Array{"if", Array{"eq", count, 0}, Array{"eq", pos, 0}, bounds};
    Value present = Array{"and", Array{"ge", i, 0}, Array{"lt", i, count}};
    Value dominates = Array{"ge", Array{"at", x, pos}, Array{"at", x, i}};
    return Array{"and", valid, Array{"if", present, dominates, true}};
  };
  tx.put(makeFunction(F, sig, step("ge")));
  tx.put(makeContract(C, F, Array{"gt", length, 0}, maximum(result, length), {}, Object{},
                      maximum(local, Array{"local", 1})));
  auto snapshot = tx.commit();
  auto run = [&](CacheMode mode, bool execute) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(), runner);
    auto law = decode(engine.run("verify_contract", C).bytes);
    ASSERT_EQ(law.at("status"), Value("proven")) << json(law);
    EXPECT_EQ(engine.events("solver_check") != 0, execute);
    EXPECT_EQ(runner.execute(engine, F, {Value(Array{-2, 5, -4, 5})}), 1);
    replay(engine, C, z3::unsat);
  };
  run(CacheMode::Persistent, true);
  run(CacheMode::Persistent, false);
  run(CacheMode::Disabled, true);

  auto edit = store.begin();
  edit.put(makeFunction(F, sig, step("le")));
  snapshot = edit.commit();
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(), runner);
    auto law = decode(engine.run("verify_contract", C).bytes);
    ASSERT_EQ(law.at("status"), Value("unknown")) << json(law);
    EXPECT_NE(engine.events("solver_check"), 0u);
    const auto &witness = law.at("details").at("counterexample");
    EXPECT_EQ(witness.at("reason"), Value("invariant_step"));
    EXPECT_EQ(witness.at("abstract"), Value(true));
    replay(engine, C, z3::sat);
  }
}

TEST(MemoryProof, CanonicalWitnessReplaysAndDistinguishesViewSources) {
  Store store(":memory:");
  auto tx = store.begin();
  Value first = Array{"at", x, 0};
  Value other = Array{"at", y, 0};
  Value nonempty = Array{"and", Array{"gt", length, 0}, Array{"gt", Array{"length", y}, 0}};
  Signature sig{{view, view}, Type::I64, memory};
  tx.put(makeFunction(F, sig, first));
  tx.put(makeFunction(G, sig, other));
  tx.put(makeContract(C, F, nonempty, Array{"eq", result, other}));
  tx.put(makeContract(D, F, true, true));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(), runner);
  auto law = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(law.at("status"), Value("disproven")) << json(law);
  const auto &witness = law.at("details").at("counterexample");
  EXPECT_EQ(witness.at("canonical"), Value(true));
  auto &args = witness.at("args").array();
  EXPECT_EQ(args, (Array{Object{{"hex", "00"}}, Object{{"hex", "01"}}}));
  EXPECT_NE(runner.execute(engine, F, args), runner.execute(engine, G, args));
  replay(engine, C, z3::sat);
  auto unsafe = decode(engine.run("verify_contract", D).bytes);
  const auto &example = unsafe.at("details").at("counterexample");
  EXPECT_EQ(example.at("reason"), Value("bounds"));
  EXPECT_EQ(example.at("location").at("operation"), Value("at"));
  EXPECT_THROW(runner.execute(engine, F, example.at("args").array()), GuardFailure);
  EquivalenceChecker check(store, snapshot, snapshot);
  auto comparison = check.compare(F, G, nonempty);
  EXPECT_EQ(comparison.status, Status::Disproven);
  EXPECT_EQ(comparison.details.at("counterexample").at("args"), Value(args));
}

TEST(MemoryProof, ReadOnlyInputViewsAndEmptyEndSlicesAreEquivalent) {
  Store store(":memory:");
  auto tx = store.begin();
  Value all = Array{"input_view"}, n = Array{"input_length"};
  Value tail = Array{"slice", all, n, 0};
  Value value = Array{"at", Array{"slice", all, 0, n}, x};
  Signature sig{{Type::I64}, Type::I64, input};
  tx.put(makeFunction(F, sig, Array{"add", Array{"length", tail}, value}));
  tx.put(makeFunction(G, sig, Array{"byte", x}));
  auto snapshot = tx.commit();
  EquivalenceChecker check(store, snapshot, snapshot);
  EXPECT_TRUE(check.compare(F, G).proven());
}

TEST(MemoryProof, EmittingAnImmutableSlicePreservesEveryByteAndTheOutputLimit) {
  Store store(":memory:");
  auto tx = store.begin();
  const Effects io{.input = true, .output = true, .memory = true};
  Signature sig{{}, Type::I64, io};
  Value all = Array{"input_view"}, n = Array{"input_length"};
  Value tail = Array{"slice", all, 1, Array{"sub", n, 1}};
  Value first = Array{"emit", Array{"byte", 0}};
  Value rest = Array{"emit_bytes", tail};
  Value joined =
      Array{"if", Array{"eq", n, 0}, 0, Array{"let", first, Array{"add", rest, 1}}};
  Value index = Array{"proof_index"};
  Value present = Array{"and", Array{"ge", index, 0}, Array{"lt", index, n}};
  Value equal = Array{"eq", Array{"output_byte", index}, Array{"at", all, index}};
  Value size = Array{"and", Array{"eq", result, n}, Array{"eq", Array{"output_length"}, n}};
  Value post = Array{"and", size, Array{"if", present, equal, true}};
  tx.put(makeFunction(F, sig, joined));
  tx.put(makeFunction(G, sig, Array{"emit_bytes", all}));
  tx.put(makeContract(C, F, true, post));
  tx.put(makeContract(D, G, true, post));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine, Policy::Critical);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  EquivalenceChecker check(store, snapshot, snapshot);
  EXPECT_TRUE(check.compare(F, G).proven());
  std::string output;
  Input bytes(std::string("abc\0x", 5));
  EXPECT_EQ(runner.execute(engine, F, {}, nullptr, &bytes, &output), Value(5));
  EXPECT_EQ(output, bytes.bytes());
}

TEST(MemoryProof, BulkOutputAccountsForTheEntireExistingPrefix) {
  Store store(":memory:");
  auto tx = store.begin();
  const Effects io{.input = true, .output = true, .memory = true};
  Value body = Array{"let", Array{"emit", 1}, Array{"emit_bytes", Array{"input_view"}}};
  tx.put(makeFunction(F, {{}, Type::I64, io}, body));
  tx.put(makeContract(C, F, true, true));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine);
  ASSERT_EQ(report.evidence.size(), 1u);
  auto &law = report.evidence.front();
  ASSERT_EQ(law.status, Status::Disproven);
  const auto &witness = law.details.at("counterexample");
  EXPECT_EQ(witness.at("reason"), "output_limit");
  EXPECT_EQ(witness.at("input_length"), MaxInputBytes);
  replay(engine, C, z3::sat);
}

TEST(MemoryProof, InductiveEachUsesTheActualRebasedElementAndIndex) {
  Store store(":memory:");
  auto tx = store.begin();
  Value element = Array{"local", 1}, index = Array{"local", 2};
  Value src = Array{"slice", x, 1, Array{"sub", length, 1}};
  Value same = Array{"eq", element, Array{"at", x, Array{"add", index, 1}}};
  Value step = Array{"assert", same, Array{"add", local, 1}};
  Value invariant = Array{"eq", local, Array{"local", 1}};
  tx.put(makeFunction(F, {{view}, Type::I64, memory}, Array{"each", src, 0, step}));
  tx.put(makeContract(
      C, F, Array{"and", Array{"gt", length, 0}, Array{"le", length, MaxIterations}},
      Array{"eq", result, Array{"sub", length, 1}}, {}, Object{}, invariant));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  EXPECT_EQ(runner.execute(engine, F, {Object{{"hex", "10abff11"}}}), Value(3));
}

TEST(MemoryProof, NumericRangeAndUnicodeVectorElementsAreCanonical) {
  Store store(":memory:");
  auto tx = store.begin();
  Value at = Array{"at", x, 0};
  Value safe = Array{"if", Array{"gt", length, 0}, at, 0};
  Value sum = Array{"each", Array{"range", 1, 5}, 0, Array{"add", local, Array{"local", 1}}};
  tx.put(makeFunction(F, {{Type::view(Type::string())}, Type::I64, memory},
                      Array{"add", sum, safe}));
  Value point = Array{"sub", result, 10};
  Value scalar = Array{"and", Array{"ge", point, 0}, Array{"le", point, 0x10ffff}};
  Value outside = Array{"or", Array{"lt", point, 0xd800}, Array{"gt", point, 0xdfff}};
  Value post = Array{"and", scalar, outside};
  tx.put(makeContract(C, F, true, post));
  tx.put(makePropertyTest(P, F, 73, 30, post));
  auto item = Type::record({{"count", Type::U8}, {"flag", Type::Bool}});
  Value count = Array{"cast", "i64", Array{"field", at, "count"}};
  tx.put(makeFunction(G, {{Type::view(Type::vector(item))}, Type::I64, memory},
                      Array{"if", Array{"gt", length, 0}, count, 0}));
  tx.put(makeContract(D, G, true, Array{"le", result, 255}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  replay(engine, D, z3::unsat);
}

TEST(MemoryProof, TableLookupsAgreeWithIterationAndDistinctKeys) {
  Store store(":memory:");
  auto tx = store.begin();
  auto map = Type::view(Type::map(Type::I64, Type::Bool));
  Value item = Array{"local", 1}, key = Array{"field", item, "key"};
  Value same = Array{"eq", Array{"get", x, key}, Array{"field", item, "value"}};
  Value step = Array{"assert", same, Array{"add", local, 1}};
  Value loop = Array{"each", x, 0, step};
  Value invariant = Array{"eq", local, Array{"local", 1}};
  tx.put(makeFunction(F, {{map}, Type::I64, memory}, loop));
  tx.put(makeContract(C, F, true, Array{"eq", result, length}, {}, Object{}, invariant));
  Value first = Array{"field", Array{"at", x, 0}, "key"};
  Value second = Array{"field", Array{"at", x, 1}, "key"};
  tx.put(makeFunction(G, {{map}, Type::Bool, memory}, Array{"ne", first, second}));
  tx.put(makeContract(D, G, Array{"ge", length, 2}, result));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  replay(engine, D, z3::unsat);
  Array items{Object{{"key", 7}, {"value", false}}, Object{{"key", 4}, {"value", true}}};
  EXPECT_EQ(runner.execute(engine, F, {Value(items)}), 2);
  EXPECT_EQ(runner.execute(engine, G, {Value(items)}), true);
}

TEST(MemoryProof, FiniteBooleanKeyDomainAndInconsistentPreconditions) {
  Store store(":memory:");
  auto tx = store.begin();
  auto set = Type::view(Type::set(Type::Bool));
  Value first = Array{"contains", x, false}, second = Array{"contains", x, true};
  Value count = Array{"add", Array{"if", first, 1, 0}, Array{"if", second, 1, 0}};
  Signature sig{{set}, Type::I64, memory};
  tx.put(makeFunction(F, sig, count));
  tx.put(makeFunction(G, sig, length));
  Value impossible = Array{"and", Array{"eq", length, 2}, Array{"not", first}};
  tx.put(makeContract(C, F, true, Array{"eq", result, length}));
  tx.put(makeContract(D, F, impossible, false));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(), runner);
  auto law = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(law.at("status"), "proven") << json(law);
  replay(engine, C, z3::unsat);
  auto vacuous = decode(engine.run("verify_contract", D).bytes);
  ASSERT_EQ(vacuous.at("status"), "unsupported") << json(vacuous);
  EXPECT_EQ(vacuous.at("details").at("reason"), "empty precondition domain");
  EquivalenceChecker check(store, snapshot, snapshot);
  EXPECT_TRUE(check.compare(F, G).proven());
  EXPECT_EQ(check.compare(F, G, impossible).status, Status::Unsupported);
}

TEST(MemoryProof, FallbackIsStrictAndMissingKeysHaveReplayableWitnesses) {
  Store store(":memory:");
  auto tx = store.begin();
  auto map = Type::view(Type::map(Type::I64, Type::I64));
  Value get = Array{"get", x, y}, found = Array{"contains", x, y};
  Signature sig{{map, Type::I64}, Type::I64, memory};
  tx.put(makeFunction(F, sig, Array{"get_or", x, y, 9}));
  tx.put(makeFunction(G, sig, get));
  tx.put(makeContract(C, F, true, Array{"eq", result, Array{"if", found, get, 9}}));
  tx.put(makeContract(D, G, Array{"eq", length, 2}, true));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(), runner);
  auto law = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(law.at("status"), "proven") << json(law);
  replay(engine, C, z3::unsat);
  auto refuted = decode(engine.run("verify_contract", D).bytes);
  ASSERT_EQ(refuted.at("status"), "disproven") << json(refuted);
  auto &example = refuted.at("details").at("counterexample");
  EXPECT_EQ(example.at("reason"), "missing_key");
  EXPECT_EQ(example.at("canonical"), true);
  auto &args = example.at("args").array();
  Array expected{Object{{"key", 1}, {"value", 0}}, Object{{"key", 2}, {"value", 0}}};
  EXPECT_EQ(args, (Array{expected, 0}));
  EXPECT_EQ(runner.execute(engine, F, args), 9);
  EXPECT_THROW(runner.execute(engine, G, args), GuardFailure);
  replay(engine, D, z3::sat);
  EquivalenceChecker check(store, snapshot, snapshot);
  EXPECT_TRUE(check.compare(F, G, found).proven());
  EXPECT_EQ(check.compare(F, G).status, Status::Disproven);
  auto edit = store.begin();
  edit.put(makeFunction(F, sig, Array{"get_or", x, y, Array{"div", 1, 0}}));
  auto changed = edit.commit();
  EquivalenceChecker strict(store, changed, changed);
  auto failure = strict.compare(F, G, found);
  ASSERT_EQ(failure.status, Status::Disproven);
  EXPECT_EQ(failure.details.at("counterexample").at("left").at("guard"), "division");
}

TEST(MemoryProof, IndexedTableGuaranteesCarryTheirOwnLookupConstraints) {
  Store store(":memory:");
  auto tx = store.begin();
  auto keyType = Type::record({{"id", Type::I64}, {"live", Type::Bool}});
  auto map = Type::view(Type::map(keyType, Type::I64));
  Signature sig{{map}, Type::I64, memory};
  Value i = Array{"proof_index"}, entry = Array{"at", x, i};
  Value present = Array{"and", Array{"ge", i, 0}, Array{"lt", i, result}};
  Value lookup = Array{"get", x, Array{"field", entry, "key"}};
  Value equal = Array{"eq", Array{"field", entry, "value"}, lookup};
  Value identity = Array{"eq", result, length};
  Value guarantee = Array{"and", identity, Array{"if", present, equal, true}};
  tx.put(makeFunction(G, sig, length));
  tx.put(makeFunction(F, sig, Array{"call", G.str(), x}));
  tx.put(makeContract(D, G, true, guarantee));
  tx.put(makeContract(C, F, true, guarantee, {D}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, D, z3::unsat);
  replay(engine, C, z3::unsat);
  EXPECT_EQ(smtObligation(engine, C).violation.find("callee_index"), std::string::npos);
}

TEST(MemoryProof, EveryBooleanMapOrderAndValueAgreesWithTheWorker) {
  Store store(":memory:");
  auto tx = store.begin();
  auto map = Type::view(Type::map(Type::Bool, Type::Bool));
  auto flag = [](Value condition, int bit) -> Value {
    return Array{"if", std::move(condition), bit, 0};
  };
  Value membership =
      Array{"add", flag(Array{"contains", x, false}, 1), flag(Array{"contains", x, true}, 2)};
  Value values = Array{"add", flag(Array{"get_or", x, false, false}, 4),
                       flag(Array{"get_or", x, true, false}, 8)};
  tx.put(makeFunction(F, {{map}, Type::I64, memory}, Array{"add", membership, values}));
  std::vector<Array> cases;
  Array expected;
  auto add = [&](Array table) {
    int answer = 0;
    Value same = true;
    for (size_t i = 0; i < table.size(); ++i) {
      auto &key = table[i].at("key"), &value = table[i].at("value");
      answer += key.boolean() ? 2 : 1;
      if (value.boolean())
        answer += key.boolean() ? 8 : 4;
      Value entry = Array{"record", Object{{"key", key}, {"value", value}}};
      same = Array{"and", std::move(same), Array{"eq", Array{"at", x, i}, entry}};
    }
    Value pre = Array{"if", Array{"eq", length, table.size()}, same, false};
    auto law = NodeID::named("boolean.table." + std::to_string(cases.size()));
    tx.put(makeContract(law, F, pre, Array{"eq", result, answer}));
    cases.push_back(Array{Value(std::move(table))});
    expected.emplace_back(answer);
  };
  add({});
  for (bool key : {false, true})
    for (bool value : {false, true}) {
      Object first{{"key", key}, {"value", value}};
      add({first});
      for (bool other : {false, true})
        add({first, Object{{"key", !key}, {"value", other}}});
    }
  ASSERT_EQ(cases.size(), 13u);
  auto snapshot = tx.commit();
  Runner worker = runner;
  worker.memoryBytes = 96;
  auto run = [&](CacheMode mode, bool fresh) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(2), worker);
    auto report = verify(engine);
    ASSERT_EQ(report.evidence.size(), 13u);
    ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
    EXPECT_EQ(engine.events("solver_check") != 0, fresh);
    EXPECT_EQ(worker.executeMany(engine, F, cases), expected);
  };
  run(CacheMode::Persistent, true);
  run(CacheMode::Persistent, false);
  run(CacheMode::Disabled, true);
}

TEST(MemoryProof, AllocationAndMutationAreNeverSharedAsPureTheorems) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature sig{{}, Type::I64, memory};
  tx.put(makeFunction(
      G, sig, Array{"try_alloc", Array{"alloc", "bytes", 1}, Array{"length", local}, 0}));
  tx.put(makeFunction(F, sig, Array{"call", G.str()}));
  tx.put(makeContract(C, G, true, Array{"eq", result, 0}));
  tx.put(makeContract(D, F, true, Array{"eq", result, 0}, {C}));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(), runner);
  auto entry = decode(engine.run("verify_contract", C).bytes);
  EXPECT_EQ(entry.at("status"), Value("proven")) << json(entry);
  EXPECT_EQ(entry.at("details").at("memory_scope"), "fresh_arena");
  EXPECT_TRUE(smtObligation(engine, C).freshArena);
  replay(engine, C, z3::unsat);
  auto law = engine.run("verify_contract", D);
  EXPECT_EQ(decode(law.bytes).at("status"), Value("unsupported"));
  EXPECT_FALSE(law.reusable);
  EXPECT_THROW(smtObligation(engine, D), Error);
  EquivalenceChecker check(store, snapshot, snapshot);
  EXPECT_EQ(check.compare(F, F).status, Status::Unsupported);
}

TEST(MemoryProof, CallerReuseTracksTheCheckedArenaScopeThroughBodyEdits) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature sig{{}, Type::I64, memory};
  tx.put(makeFunction(G, sig, 0));
  tx.put(makeFunction(F, sig, Array{"call", G.str()}));
  tx.put(makeContract(D, G, true, Array{"eq", result, 0}));
  tx.put(makeContract(C, F, true, Array{"eq", result, 0}, {D}));
  auto base = tx.commit();
  auto run = [&](const Snapshot &view, CacheMode mode, bool share, size_t executions) {
    Engine engine(store, view, mode);
    registerVerification(engine, Target::native(), runner);
    auto law = engine.run("verify_contract", C);
    auto evidence = decode(law.bytes);
    EXPECT_EQ(evidence.at("status"), share ? "proven" : "unsupported") << json(evidence);
    EXPECT_EQ(law.reusable, share);
    EXPECT_EQ(engine.stats("verify_contract").executions, executions);
    if (share) {
      EXPECT_FALSE(smtObligation(engine, C).freshArena);
    } else {
      EXPECT_THROW(smtObligation(engine, C), Error);
      EXPECT_TRUE(smtObligation(engine, D).freshArena);
    }
    return evidence;
  };
  auto valid = run(base, CacheMode::Persistent, true, 2);
  EXPECT_EQ(valid, run(base, CacheMode::Persistent, true, 0));
  auto edit = store.begin();
  edit.put(makeFunction(G, sig, Array{"add", 0, 0}));
  auto unchanged = edit.commit();
  EXPECT_EQ(valid, run(unchanged, CacheMode::Persistent, true, 1));
  EXPECT_EQ(valid, run(unchanged, CacheMode::Disabled, true, 2));
  auto local = store.begin();
  local.put(makeFunction(G, sig, Array{"try_alloc", Array{"alloc", "bytes", 1}, 0, 0}));
  auto freshOnly = local.commit();
  auto blocked = run(freshOnly, CacheMode::Persistent, false, 2);
  EXPECT_EQ(blocked, run(freshOnly, CacheMode::Disabled, false, 2));
  EXPECT_EQ(valid, run(base, CacheMode::Persistent, true, 0));
}

TEST(MemoryProof, AnEntryOnlyPostconditionCannotBecomeACalleeAssumption) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature sig{{}, Type::I64, memory};
  tx.put(makeFunction(G, sig, 0));
  tx.put(makeFunction(F, sig, Array{"call", G.str()}));
  tx.put(makeContract(C, G, true, Array{"eq", used, 0}));
  tx.put(makeContract(D, F, true, true, {C}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto entry = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(entry.at("status"), Value("proven")) << json(entry);
  EXPECT_EQ(entry.at("details").at("memory_scope"), "fresh_arena");
  replay(engine, C, z3::unsat);
  auto law = engine.run("verify_contract", D);
  EXPECT_EQ(decode(law.bytes).at("status"), Value("unsupported"));
  EXPECT_FALSE(law.reusable);
  EXPECT_THROW(smtObligation(engine, D), Error);
}

TEST(MemoryProof, InvalidTextIsRejectedEvenOnAnExhaustedArena) {
  Store store(":memory:");
  auto tx = store.begin();
  Value body = Array{"try_alloc", Array{"alloc", "string", 0},
                     Array{"mut", local, Array{"try_push", local, x}}, false};
  Value valid = Array{"and", Array{"ge", x, 0}, Array{"lt", x, 0xd800}};
  tx.put(makeFunction(F, {{Type::I64}, Type::Bool, memory}, body));
  Value minimum = Array{"if", Array{"lt", x, 128}, 49, 52};
  tx.put(makeContract(C, F, valid, Array{"eq", result, Array{"ge", limit, minimum}}));
  tx.put(makeContract(D, F, true, true));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto good = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(good.at("status"), Value("proven")) << json(good);
  replay(engine, C, z3::unsat);
  auto unsafe = decode(engine.run("verify_contract", D).bytes);
  ASSERT_EQ(unsafe.at("status"), Value("disproven")) << json(unsafe);
  auto &example = unsafe.at("details").at("counterexample");
  EXPECT_EQ(example.at("memory_bytes"), 48);
  EXPECT_EQ(example.at("args"), Value(Array{0xd800}));
  EXPECT_EQ(example.at("reason"), "unicode");
  replay(engine, D, z3::sat);
  Runner worker = runner;
  worker.memoryBytes = 48;
  try {
    worker.execute(engine, F, {0xd800});
    FAIL() << "expected an invalid scalar";
  } catch (const GuardFailure &failure) {
    EXPECT_EQ(failure.code, "unicode");
  }
}

TEST(MemoryProof, FailedReservationAndNestedAllocationDoNotLeak) {
  Store store(":memory:");
  auto tx = store.begin();
  Value body = Array{"let", Array{"alloc", "bytes", 2},
                     Array{"mut", local,
                           Array{"let", Array{"push", local, 3},
                                 Array{"if", Array{"try_reserve", Array{"local", 1}, 12},
                                       Array{"clear", Array{"local", 1}},
                                       Array{"length", Array{"local", 1}}}}}};
  Value nested = Array{"let", Array{"alloc", "bytes", 0},
                       Array{"try_alloc", Array{"alloc", "bytes", 3}, used, used}};
  Value post = Array{"and", Array{"eq", used, 0},
                     Array{"if", Array{"ge", limit, 60},
                           Array{"and", Array{"eq", result, 0}, Array{"eq", peak, 60}},
                           Array{"and", Array{"eq", result, 1}, Array{"eq", peak, 50}}}};
  tx.put(makeFunction(F, {{}, Type::I64, memory}, body));
  tx.put(makeFunction(G, {{}, Type::I64, memory}, nested));
  tx.put(makeContract(C, F, Array{"ge", limit, 50}, post));
  tx.put(
      makeContract(D, G, Array{"ge", limit, 48},
                   Array{"and", Array{"eq", peak, result},
                         Array{"eq", result, Array{"if", Array{"ge", limit, 99}, 99, 48}}}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  replay(engine, D, z3::unsat);
  for (auto bytes : {50, 59, 60, 98, 99}) {
    Runner worker = runner;
    worker.memoryBytes = bytes;
    EXPECT_EQ(worker.execute(engine, F, {}), bytes >= 60 ? 0 : 1);
    EXPECT_EQ(worker.execute(engine, G, {}), bytes >= 99 ? 99 : 48);
  }
}

TEST(MemoryProof, FalliblePushIsAtomicAndCleanupRestoresEveryBudget) {
  Store store(":memory:");
  auto tx = store.begin();
  Value recover = Array{"if", Array{"try_push", local, 254},
                        Array{"at", Array{"slice", local, 0, 1}, 0}, Array{"length", local}};
  Value body =
      Array{"try_alloc", Array{"alloc", "bytes", 0}, Array{"mut", local, recover}, -1};
  Value expected =
      Array{"if", Array{"lt", limit, 48}, -1, Array{"if", Array{"eq", limit, 48}, 0, 254}};
  Value high =
      Array{"if", Array{"lt", limit, 48}, 0, Array{"if", Array{"eq", limit, 48}, 48, 49}};
  Value accounting = Array{"and", Array{"eq", used, 0}, Array{"eq", peak, high}};
  tx.put(makeFunction(F, {{}, Type::I64, memory}, body));
  tx.put(makeContract(C, F, true, Array{"and", accounting, Array{"eq", result, expected}}));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  for (auto bytes : {0, 47, 48, 49, 64}) {
    Runner worker = runner;
    worker.memoryBytes = bytes;
    MemoryReport stats;
    auto value =
        worker.execute(engine, F, {}, nullptr, nullptr, nullptr, nullptr, {}, &stats);
    EXPECT_EQ(value, bytes < 48 ? -1 : bytes == 48 ? 0 : 254);
    EXPECT_EQ(stats.peak, bytes < 48 ? 0 : bytes == 48 ? 48 : 49);
  }
}

TEST(MemoryProof, AllocationAndGrowthWitnessesReplayInTheWorker) {
  Store store(":memory:");
  auto tx = store.begin();
  Value body =
      Array{"let", Array{"alloc", "bytes", 0}, Array{"mut", local, Array{"push", local, 97}}};
  tx.put(makeFunction(F, {{}, Type::I64, memory}, body));
  tx.put(makeContract(C, F, true, true));
  tx.put(makeContract(D, F, Array{"ge", limit, 48}, true));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  for (auto claim : {C, D}) {
    auto law = decode(engine.run("verify_contract", claim).bytes);
    ASSERT_EQ(law.at("status"), Value("disproven")) << json(law);
    auto &example = law.at("details").at("counterexample");
    EXPECT_EQ(example.at("canonical"), true);
    EXPECT_EQ(example.at("memory_bytes"), claim == C ? 0 : 48);
    EXPECT_EQ(example.at("reason"), "allocation");
    EXPECT_EQ(example.at("location").at("operation"), claim == C ? "alloc" : "push");
    replay(engine, claim, z3::sat);
    Runner worker = runner;
    worker.memoryBytes = example.at("memory_bytes").integer();
    try {
      worker.execute(engine, F, {});
      FAIL() << "expected an allocation failure";
    } catch (const GuardFailure &failure) {
      EXPECT_EQ(failure.code, "allocation");
    }
  }
}

TEST(MemoryProof, ReservingAndDroppingAVectorKeepsOnlyLiveCharges) {
  Store store(":memory:");
  auto tx = store.begin();
  Value parent = Array{"local", 1};
  Value reserve = Array{"reserve", local, x};
  Value filled = Array{"let", Array{"push", parent, y}, Array{"at", Array{"local", 2}, 0}};
  Value write = Array{"mut", local, Array{"let", reserve, filled}};
  Value release =
      Array{"let", Array{"drop", parent}, Array{"assert", Array{"eq", used, 0}, parent}};
  Value body = Array{"let", Array{"alloc", Type::vector(Type::I64).value(), 0},
                     Array{"let", write, release}};
  Value fits = Array{"and", Array{"ge", x, 1}, Array{"le", x, 128}};
  Value bytes = Array{"add", 48, Array{"mul", x, 8}};
  Value pre = Array{"and", fits, Array{"ge", limit, bytes}};
  Value post = Array{"and", Array{"eq", result, y}, Array{"eq", peak, bytes}};
  tx.put(makeFunction(F, {{Type::I64, Type::I64}, Type::I64, memory}, body));
  tx.put(makeContract(C, F, pre, post));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  Runner worker = runner;
  worker.memoryBytes = 48 + 8 * 127;
  EXPECT_EQ(worker.execute(engine, F, {127, -9}), -9);
}

TEST(MemoryProof, StrictNestedWritesAreVisibleAndEmittedSlicesAreSnapshots) {
  Store store(":memory:");
  auto tx = store.begin();
  const Effects writer{.output = true, .memory = true};
  Value first = Array{"put", local, 0, Array{"push", local, 0}};
  Value second = Array{"local", 1}, third = Array{"local", 2}, fourth = Array{"local", 3};
  Value emit = Array{"emit_bytes", Array{"slice", second, 0, 1}};
  Value change = Array{"put", third, 0, 77};
  Value body =
      Array{"let", Array{"alloc", "bytes", 1},
            Array{"mut", local,
                  Array{"let", first,
                        Array{"let", emit, Array{"let", change, Array{"at", fourth, 0}}}}}};
  Value post = Array{"and", Array{"eq", result, 77}, Array{"eq", Array{"output_byte", 0}, 1}};
  tx.put(makeFunction(F, {{}, Type::I64, writer}, body));
  tx.put(makeContract(C, F, Array{"ge", limit, 49}, post));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  std::string output;
  EXPECT_EQ(runner.execute(engine, F, {}, nullptr, nullptr, &output), 77);
  EXPECT_EQ(output, "\1");
}

TEST(MemoryProof, BulkAppendChecksEveryInputByteAndRecoversAtomically) {
  Store store(":memory:");
  auto tx = store.begin();
  const Effects io{.input = true, .output = true, .memory = true};
  Value n = Array{"input_length"}, i = Array{"proof_index"};
  Value copy = Array{"if", Array{"try_extend", local, Array{"input_view"}},
                     Array{"emit_bytes", local}, Array{"length", local}};
  Value body = Array{"try_alloc", Array{"alloc", "bytes", 0}, Array{"mut", local, copy}, 0};
  Value fits = Array{"ge", limit, Array{"add", n, 48}};
  Value expected = Array{"if", fits, n, 0};
  Value size = Array{"and", Array{"eq", result, expected},
                     Array{"eq", Array{"output_length"}, expected}};
  Value present = Array{"and", Array{"ge", i, 0}, Array{"lt", i, expected}};
  Value matches = Array{"eq", Array{"output_byte", i}, Array{"byte", i}};
  Value post = Array{"and", size, Array{"if", present, matches, true}};
  tx.put(makeFunction(F, {{}, Type::I64, io}, body));
  tx.put(makeContract(C, F, true, post));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  replay(engine, C, z3::unsat);
  const Input data("hello");
  for (auto bytes : {0, 48, 52, 53}) {
    Runner worker = runner;
    worker.memoryBytes = bytes;
    std::string output;
    MemoryReport memory;
    EXPECT_EQ(worker.execute(engine, F, {}, nullptr, &data, &output, nullptr, {}, &memory),
              bytes == 53 ? 5 : 0);
    EXPECT_EQ(output, bytes == 53 ? "hello" : "");
    EXPECT_EQ(memory.peak, bytes == 0 ? 0 : bytes == 53 ? 53 : 48);
  }
}

TEST(MemoryProof, BulkCopyClipsAndSnapshotsPriorWritesInOrder) {
  Store store(":memory:");
  auto tx = store.begin();
  const Effects io{.input = true, .output = true, .memory = true};
  Value n = Array{"input_length"}, first = Array{"local", 1}, second = Array{"local", 2},
        third = Array{"local", 3}, fourth = Array{"local", 4};
  Value populate = Array{
      "mut", local,
      Array{"let", Array{"extend", local, Array{"input_view"}}, Array{"put", first, 1, 66}}};
  Value copy = Array{"mut", local,
                     Array{"let", Array{"push", local, 65},
                           Array{"extend", first, Array{"slice", fourth, 1, 2}}}};
  Value overwrite = Array{"mut", third, Array{"put", local, 2, 75}};
  Value read = Array{"let", Array{"emit_bytes", second}, Array{"at", third, 2}};
  Value destination = Array{"let", Array{"alloc", "bytes", 2},
                            Array{"let", copy, Array{"let", overwrite, read}}};
  Value body = Array{"let", Array{"alloc", "bytes", 0}, Array{"let", populate, destination}};
  Value pre = Array{"and", Array{"ge", n, 3}, Array{"ge", limit, Array{"add", n, 100}}};
  auto check = [](int index, Value value) -> Value {
    return Array{"eq", Array{"output_byte", index}, std::move(value)};
  };
  Value post =
      Array{"and", Array{"eq", result, Array{"byte", 2}},
            Array{"and", check(0, 65), Array{"and", check(1, 66), check(2, result)}}};
  tx.put(makeFunction(F, {{}, Type::I64, io}, body));
  tx.put(makeContract(C, F, pre, post));
  tx.put(makeContract(D, F, pre, Array{"eq", result, 75}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto law = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(law.at("status"), "proven") << json(law);
  replay(engine, C, z3::unsat);
  auto bad = decode(engine.run("verify_contract", D).bytes);
  ASSERT_EQ(bad.at("status"), "disproven") << json(bad);
  auto &example = bad.at("details").at("counterexample");
  auto bytes = Input::parse(example.at("input"));
  Runner worker = runner;
  worker.memoryBytes = example.at("memory_bytes").unsignedInteger();
  std::string output;
  EXPECT_EQ(worker.execute(engine, F, {}, nullptr, &bytes, &output), example.at("actual"));
  EXPECT_EQ(output, Output::parse(example.at("output")).bytes());
  EXPECT_EQ(output.substr(0, 2), "AB");
  EXPECT_NE(output[2], 75);
}

TEST(MemoryProof, LocalTableUpdatesReplaceInPlaceAndFailedGrowthIsAtomic) {
  Store store(":memory:");
  auto tx = store.begin();
  const auto table = Type::map(Type::I64, Type::I64);
  const Value m = Array{"local", 1}, p = Array{"local", 2};
  Value first = Array{"insert", local, x, 7};
  Value second = Array{"try_insert", m, y, 9};
  Value value = Array{"get", p, x};
  Value other = Array{"get_or", p, y, 11};
  Value info = Array{"record", Object{{"accepted", local},
                                      {"before", value},
                                      {"after", other},
                                      {"count", Array{"length", p}}}};
  auto type = Type::record({{"accepted", Type::Bool},
                            {"before", Type::I64},
                            {"after", Type::I64},
                            {"count", Type::I64}});
  Value body = Array{"let", Array{"alloc", table.value(), 1},
                     Array{"mut", local, Array{"let", first, Array{"let", second, info}}}};
  tx.put(makeFunction(F, {{Type::I64, Type::I64}, type, memory}, body));
  Value equal = Array{"eq", x, y}, enough = Array{"ge", limit, 96};
  Value accepted = Array{"or", equal, enough};
  Value expected =
      Array{"record", Object{{"accepted", accepted},
                             {"before", Array{"if", equal, 9, 7}},
                             {"after", Array{"if", accepted, 9, 11}},
                             {"count", Array{"if", equal, 1, Array{"if", enough, 2, 1}}}}};
  Value pre = Array{"ge", limit, 72};
  Value post = Array{"and", Array{"eq", used, 0}, Array{"eq", result, expected}};
  tx.put(makeContract(C, F, pre, post));
  tx.put(makeContract(D, F, pre, Array{"field", result, "accepted"}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto law = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(law.at("status"), "proven") << json(law);
  // Bounded local tables have no unknown backing array. Exporting one
  // forces the replaying solver to prove that arbitrary rows are dead.
  EXPECT_EQ(smtObligation(engine, C).violation.find("view_data_"), std::string::npos);
  replay(engine, C, z3::unsat);
  auto bad = decode(engine.run("verify_contract", D).bytes);
  ASSERT_EQ(bad.at("status"), "disproven") << json(bad);
  auto &example = bad.at("details").at("counterexample");
  Runner worker = runner;
  worker.memoryBytes = example.at("memory_bytes").unsignedInteger();
  EXPECT_EQ(worker.memoryBytes, 72u);
  auto actual = worker.execute(engine, F, example.at("args").array());
  EXPECT_EQ(actual, example.at("actual"));
  EXPECT_EQ(actual.at("accepted"), false);
}

TEST(MemoryProof, LocalSetRemoveUsesLastDenseRowAndIterationSkipsDuplicates) {
  Store store(":memory:");
  auto tx = store.begin();
  auto set = Type::set(Type::I64);
  auto actions = Array{"array", Array{"insert", local, x}, Array{"insert", local, y},
                       Array{"insert", local, x}, Array{"remove", local, x}};
  Value m = Array{"local", 1};
  Value remain = Array{"each", m, 0, Array{"add", local, m}};
  Value check = Array{"and", Array{"not", Array{"contains", m, x}},
                      Array{"eq", Array{"contains", m, y}, Array{"ne", x, y}}};
  Value body =
      Array{"let", Array{"alloc", set.value(), 2},
            Array{"mut", local, Array{"let", actions, Array{"assert", check, remain}}}};
  tx.put(makeFunction(F, {{Type::I64, Type::I64}, Type::I64, memory}, body));
  tx.put(makeContract(C, F, Array{"ge", limit, 80},
                      Array{"eq", result, Array{"if", Array{"eq", x, y}, 0, y}}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto law = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(law.at("status"), "proven") << json(law);
  replay(engine, C, z3::unsat);
  EXPECT_EQ(runner.execute(engine, F, {4, 4}), 0);
  EXPECT_EQ(runner.execute(engine, F, {3, -7}), -7);
}

TEST(MemoryProof, ConditionalSetRowsSurviveRemovalReinsertionAndSorting) {
  Store store(":memory:");
  auto tx = store.begin();
  auto set = Type::set(Type::Bool);
  Value actions = Array{"array", Array{"if", x, Array{"insert", local, false}, false},
                        Array{"insert", local, true}, Array{"remove", local, false},
                        Array{"insert", local, false}};
  Value m = Array{"local", 1}, p = Array{"local", 2};
  Value sorted = Array{"and", Array{"not", Array{"at", p, 0}}, Array{"at", p, 1}};
  Value read = Array{"let", actions, Array{"let", Array{"sort", m}, sorted}};
  Value body = Array{"let", Array{"alloc", set.value(), 2}, Array{"mut", local, read}};
  tx.put(makeFunction(F, {{Type::Bool}, Type::Bool, memory}, body));
  tx.put(makeContract(C, F, Array{"ge", limit, 80}, result));
  auto snapshot = tx.commit();
  for (auto mode : {CacheMode::Persistent, CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(), runner);
    auto law = decode(engine.run("verify_contract", C).bytes);
    ASSERT_EQ(law.at("status"), "proven") << json(law);
    replay(engine, C, z3::unsat);
    EXPECT_EQ(runner.execute(engine, F, {false}), true);
    EXPECT_EQ(runner.execute(engine, F, {true}), true);
  }
}

TEST(MemoryProof, CheckedHeapsortProvesAnExtremumAndReplaysAFalseClaim) {
  Store store(":memory:");
  auto tx = store.begin();
  const auto v = Type::vector(Type::I64);
  Value actions = Array{"array", Array{"push", local, x}, Array{"push", local, 0},
                        Array{"push", local, y}, Array{"sort", local}};
  Value m = Array{"local", 1};
  auto at = [&](int i) -> Value { return Array{"at", m, i}; };
  Value ordered = Array{"and", Array{"le", at(0), at(1)}, Array{"le", at(1), at(2)}};
  Value body =
      Array{"let", Array{"alloc", v.value(), 3},
            Array{"mut", local, Array{"let", actions, Array{"assert", ordered, at(2)}}}};
  tx.put(makeFunction(F, {{Type::I64, Type::I64}, Type::I64, memory}, body));
  Value pre = Array{"ge", limit, 72};
  Value max = Array{"if", Array{"ge", x, y}, x, y};
  tx.put(
      makeContract(C, F, pre, Array{"eq", result, Array{"if", Array{"gt", max, 0}, max, 0}}));
  tx.put(makeContract(D, F, pre, Array{"eq", result, 0}));
  auto snapshot = tx.commit();
  auto check = [&](CacheMode mode) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(2), runner);
    auto law = decode(engine.run("verify_contract", C).bytes);
    EXPECT_EQ(law.at("status"), "proven") << json(law);
    return law;
  };
  auto cold = check(CacheMode::Persistent);
  EXPECT_EQ(cold, check(CacheMode::Persistent));
  EXPECT_EQ(cold, check(CacheMode::Disabled));
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(2), runner);
  replay(engine, C, z3::unsat);
  auto falseClaim = decode(engine.run("verify_contract", D).bytes);
  ASSERT_EQ(falseClaim.at("status"), "disproven") << json(falseClaim);
  auto &example = falseClaim.at("details").at("counterexample");
  EXPECT_EQ(runner.execute(engine, F, example.at("args").array()), example.at("actual"));
}

TEST(MemoryProof, SortingRecordKeysPreservesTiesAndTableLookups) {
  Store store(":memory:");
  auto tx = store.begin();
  const auto item = Type::record({{"order", Type::I64}, {"payload", Type::I64}});
  auto v = Type::vector(item);
  auto push = [&](Value order, int tag) -> Value {
    return Array{"push", local, Array{"record", Object{{"order", order}, {"payload", tag}}}};
  };
  Value actions = Array{"array", push(x, 17), push(y, 18), Array{"sort_by", local, "order"}};
  Value first = Array{"at", Array{"local", 1}, 0};
  Value body =
      Array{"let", Array{"alloc", v.value(), 2},
            Array{"mut", local, Array{"let", actions, Array{"field", first, "payload"}}}};
  tx.put(makeFunction(F, {{Type::I64, Type::I64}, Type::I64, memory}, body));
  // With two equal keys the final heap extraction swaps both rows.
  tx.put(makeContract(C, F, Array{"ge", limit, 80},
                      Array{"eq", result, Array{"if", Array{"lt", x, y}, 17, 18}}));

  auto table = Type::map(Type::I64, Type::I64);
  Value add = Array{"array", Array{"insert", local, x, 1}, Array{"insert", local, y, 2}};
  Value m = Array{"local", 1}, p = Array{"local", 2};
  Value entries = Array{"let", add, Array{"let", Array{"sort", m}, Array{"get", p, x}}};
  tx.put(makeFunction(
      G, {{Type::I64, Type::I64}, Type::I64, memory},
      Array{"let", Array{"alloc", table.value(), 2}, Array{"mut", local, entries}}));
  tx.put(makeContract(D, G, Array{"ge", limit, 96},
                      Array{"eq", result, Array{"if", Array{"eq", x, y}, 2, 1}}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  for (auto id : {C, D}) {
    auto law = decode(engine.run("verify_contract", id).bytes);
    ASSERT_EQ(law.at("status"), "proven") << json(law);
    // Both rows fit the initial capacity. The symbolic heap must not
    // force a replaying solver to reason about table growth and division.
    auto script = smtObligation(engine, id).violation;
    EXPECT_EQ(script.find("bvudiv"), std::string::npos);
    if (id == D) {
      EXPECT_EQ(script.find("view_data_"), std::string::npos);
    }
    replay(engine, id, z3::unsat);
  }
  EXPECT_EQ(runner.execute(engine, F, {9, 9}), 18);
  EXPECT_EQ(runner.execute(engine, F, {-1, 1}), 17);
  EXPECT_EQ(runner.execute(engine, G, {11, 7}), 1);
}

TEST(MemoryProof, SortingAMapUsesTheSelectedSignedKeyLaneAndKeepsBooleanValues) {
  Store store(":memory:");
  auto tx = store.begin();
  auto key = Type::record({{"id", Type::I64}, {"rank", Type::I8}});
  auto table = Type::map(key, Type::Bool);
  Value a = Array{"cast", "i8", x}, b = Array{"cast", "i8", y};
  Value first = Array{"record", Object{{"id", 7}, {"rank", a}}};
  Value second = Array{"record", Object{{"id", 1}, {"rank", b}}};
  Value insert = Array{"array", Array{"insert", local, first, true},
                       Array{"insert", local, second, false}};
  Value m = Array{"local", 1}, sorted = Array{"local", 2};
  Value index =
      Array{"and", Array{"get", sorted, first}, Array{"not", Array{"get", sorted, second}}};
  Value top = Array{"field", Array{"at", sorted, 0}, "value"};
  Value read = Array{"let", insert,
                     Array{"let", Array{"sort_by", m, "rank"}, Array{"assert", index, top}}};
  Value body = Array{"let", Array{"alloc", table.value(), 2}, Array{"mut", local, read}};
  tx.put(makeFunction(F, {{Type::I64, Type::I64}, Type::Bool, memory}, body));
  // Equal ranks exchange places during the final extraction.
  tx.put(makeContract(C, F, Array{"ge", limit, 112}, Array{"eq", result, Array{"lt", a, b}}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  auto law = decode(engine.run("verify_contract", C).bytes);
  ASSERT_EQ(law.at("status"), "proven") << json(law);
  replay(engine, C, z3::unsat);
  EXPECT_EQ(runner.execute(engine, F, {255, 0}), true);
  EXPECT_EQ(runner.execute(engine, F, {1, 128}), false);
  EXPECT_EQ(runner.execute(engine, F, {1, 257}), false);
}

TEST(MemoryProof, FloatingOrderMatchesNumericComparisonForBothPrecisions) {
  Store store(":memory:");
  for (Type scalar : {Type::F32, Type::F64}) {
    auto tx = store.begin();
    auto values = Type::vector(scalar);
    Value operations = Array{"array", Array{"push", local, x}, Array{"push", local, y},
                             Array{"sort", local}};
    Value first = Array{"at", Array{"local", 1}, 0};
    Value body = Array{"let", Array{"alloc", values.value(), 2},
                       Array{"mut", local, Array{"let", operations, first}}};
    tx.put(makeFunction(F, {{scalar, scalar}, scalar, memory}, body));
    tx.put(makeContract(C, F, Array{"ge", limit, 64},
                        Array{"eq", result, Array{"if", Array{"lt", x, y}, x, y}}));
    auto snapshot = tx.commit();
    Engine engine(store, snapshot);
    registerVerification(engine, Target::native(2), runner);
    auto law = decode(engine.run("verify_contract", C).bytes);
    ASSERT_EQ(law.at("status"), "proven") << json(law);
    replay(engine, C, z3::unsat, "ALL");
    // The expression and contract are unchanged when precision changes.
    // The exported ordering formula must follow the new scalar type.
    EXPECT_EQ(engine.stats("smt").executions, 1u);
    auto script = smtObligation(engine, C).violation;
    for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
      Engine repeat(store, snapshot, mode);
      registerVerification(repeat, Target::native(2), runner);
      EXPECT_EQ(smtObligation(repeat, C).violation, script);
      EXPECT_EQ(repeat.stats("smt").executions, mode == CacheMode::Persistent ? 0u : 1u);
    }
    // Test both sides of the sign bit and the smallest subnormal.
    double tiny = scalar == Type::F32 ? 0x1p-149 : 0x1p-1074;
    EXPECT_EQ(runner.execute(engine, F, {-1.25, -2.0}), Value(-2.0));
    EXPECT_EQ(runner.execute(engine, F, {tiny, 0.0}), Value(0.0));
    EXPECT_EQ(runner.execute(engine, F, {-tiny, tiny}), Value(-tiny));
  }
}

TEST(MemoryProof, UnboundedSortAndNestedStorageCannotSupplyTheorems) {
  Store store(":memory:");
  auto tx = store.begin();
  Value body = Array{"let", Array{"alloc", "bytes", 0},
                     Array{"mut", local,
                           Array{"let", Array{"extend", local, Array{"input_view"}},
                                 Array{"sort", Array{"local", 1}}}}};
  tx.put(makeFunction(F, {{}, Type::I64, input}, body));
  tx.put(makeContract(C, F, true, true));
  tx.put(makeFunction(G, {{Type::vector(Type::string())}, Type::I64, memory}, length));
  tx.put(makeContract(D, G, true, true));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  for (auto id : {C, D}) {
    auto law = engine.run("verify_contract", id);
    EXPECT_EQ(decode(law.bytes).at("status"), "unsupported");
    EXPECT_FALSE(law.reusable);
    EXPECT_THROW(smtObligation(engine, id), Error);
  }
}

TEST(MemoryEvidence, SampledNestedTableProjectionsPreserveKeyAndValueLoans) {
  Store store(":memory:");
  auto tx = store.begin();
  auto type = Type::map(Type::string(), Type::vector(Type::string()));
  tx.put(makeFunction(F, {{type}, type, memory}, Array{"move", x}));
  Value first = Array{"at", result, 0};
  Value key = Array{"field", first, "key"};
  Value value = Array{"field", first, "value"};
  Value read = Array{"get", x, key};
  Value property = Array{"if", Array{"gt", length, 0},
                         Array{"and", Array{"contains", result, key},
                               Array{"eq", Array{"length", value}, Array{"length", read}}},
                         Array{"eq", Array{"length", result}, 0}};
  tx.put(makePropertyTest(P, F, 42, 24, property));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto law = decode(engine.run("run_test", P).bytes);
  ASSERT_EQ(law.at("status"), "passed") << json(law);
  EXPECT_EQ(law.at("details").at("generator"), 4);
}

TEST(MemoryEvidence, MultiMegabyteArgumentsAndOwnedResultsStayOutsideTheHeader) {
  Store store(":memory:");
  auto tx = store.begin();
  const Effects writer{.output = true, .memory = true};
  Value tail = Array{"slice", x, 1, Array{"sub", length, 1}};
  tx.put(makeFunction(G, {{view}, Type::I64, writer}, Array{"emit_bytes", x}));
  tx.put(makeFunction(F, {{Type::bytes()}, Type::bytes(), writer},
                      Array{"let", Array{"call", G.str(), tail}, Array{"move", x}}));
  Engine engine(store, tx.commit());
  Runner worker = runner;
  worker.timeout = std::chrono::seconds(30);
  const size_t size = 2 * 1024 * 1024 + 17;
  worker.memoryBytes = size + 48;
  registerVerification(engine, Target::native(2), worker);
  std::string payload(size, '\0');
  for (size_t i = 0; i < size; ++i)
    payload[i] = static_cast<char>(i % 251);
  Array args{Type::bytes().decodeCollection(payload)};
  std::string captured;
  MemoryReport report;
  auto value =
      worker.execute(engine, F, args, nullptr, nullptr, &captured, nullptr, {}, &report);
  EXPECT_EQ(report.peak, size + 48);
  EXPECT_EQ(report.allocations, 1u);
  EXPECT_TRUE(value == args.front());
  EXPECT_TRUE(captured == std::string_view(payload).substr(1));
  // An import failure must report the affected case without publishing data.
  --worker.memoryBytes;
  captured = "unchanged";
  try {
    worker.execute(engine, F, args, nullptr, nullptr, &captured, nullptr, {}, &report);
    FAIL() << "expected an allocation failure";
  } catch (const GuardFailure &failure) {
    EXPECT_EQ(failure.code, "allocation");
    EXPECT_EQ(failure.site, 0u);
    EXPECT_EQ(failure.index, 0u);
    EXPECT_EQ(failure.node, F.str());
  }
  EXPECT_EQ(captured, "unchanged");
  EXPECT_EQ(report.peak, size + 48);
}

TEST(MemoryEvidence, BorrowedBatchRowsAreImportedIndependentlyAndInOrder) {
  Store store(":memory:");
  auto tx = store.begin();
  auto bytes = Type::bytes();
  Value append = Array{"mut", x, Array{"push", local, 65}};
  tx.put(makeFunction(F, {{bytes}, bytes, memory}, Array{"let", append, Array{"move", x}}));
  auto snapshot = tx.commit();
  Array empty{bytes.decodeCollection("")};
  Array first{bytes.decodeCollection("X")};
  Array second{bytes.decodeCollection("YZ")};
  // The graph receives three owners, even though the first and last
  // rows refer to exactly the same host object.
  Runner::Row rows[]{first, second, first};
  Runner worker = runner;
  worker.memoryBytes = 51;
  std::vector<MemoryReport> reports;
  auto run = [&](CacheMode mode) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(2), worker);
    return worker.executeRows(engine, F, rows, nullptr, nullptr, nullptr, nullptr, {},
                              &reports);
  };
  Array expected{bytes.decodeCollection("XA"), bytes.decodeCollection("YZA"),
                 bytes.decodeCollection("XA")};
  EXPECT_EQ(run(CacheMode::Persistent), expected);
  EXPECT_EQ(run(CacheMode::Persistent), expected);
  EXPECT_EQ(run(CacheMode::Disabled), expected);
  EXPECT_EQ(first.front(), bytes.decodeCollection("X"));
  ASSERT_EQ(reports.size(), 3u);
  EXPECT_EQ(reports[0].peak, 50u);
  EXPECT_EQ(reports[1].peak, 51u);
  EXPECT_EQ(reports[2].peak, 50u);
  rows[0] = empty;
  --worker.memoryBytes;
  try {
    run(CacheMode::Persistent);
    FAIL() << "expected growth in the second row to exceed its budget";
  } catch (const GuardFailure &failure) {
    EXPECT_EQ(failure.index, 1u);
    EXPECT_EQ(failure.code, "allocation");
    ASSERT_TRUE(failure.location);
    EXPECT_EQ(failure.location->operation, "push");
  }
  // Even the first row's successful allocation must stay unpublished.
  EXPECT_EQ(reports[0].peak, 50u);
  EXPECT_EQ(reports[1].peak, 51u);
}

TEST(MemoryEvidence, FullWidthElementsUseBoundedScratchAndCompactDescriptors) {
  Store store(":memory:");
  auto tx = store.begin();
  auto item = Type::array(Type::I64, MaxSlots);
  auto vector = Type::vector(item);
  auto map = Type::map(Type::I64, Type::array(Type::I64, MaxSlots - 1));
  Value modify = Array{"mut", x, Array{"put", local, 0, Array{"at", local, 1}}};
  tx.put(makeFunction(F, {{vector}, vector, memory}, Array{"let", modify, Array{"move", x}}));
  Value read = Array{"get_or", local, 42, Array{"get", local, 0}};
  tx.put(makeFunction(
      G, {{map}, map, memory},
      Array{"let", Array{"mut", x, Array{"insert", local, 42, read}}, Array{"move", x}}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(2), runner);
  Array row;
  for (size_t i = 0; i < MaxSlots; ++i)
    row.emplace_back(3 * i + 1);
  Value data = Array{Array(MaxSlots, 0), row};
  EXPECT_EQ(runner.execute(engine, F, {data}), Value(Array{row, row}));
  row.pop_back();
  Object pair{{"key", 0}, {"value", row}};
  Value inputMap = Array{pair};
  EXPECT_EQ(runner.execute(engine, G, {inputMap}),
            Value(Array{pair, Object{{"key", 42}, {"value", row}}}));
}

TEST(MemoryEvidence, BudgetChangesInvalidateTestsAndMatchFreshExecution) {
  Store store(":memory:");
  auto tx = store.begin();
  Value success = Array{"let", Array{"mut", local, Array{"push", local, 42}},
                        Array{"move", Array{"local", 1}}};
  Value body =
      Array{"try_alloc", Array{"alloc", "bytes", 1}, success, Array{"alloc", "bytes", 0}};
  tx.put(makeFunction(F, {{}, Type::bytes(), memory}, body));
  tx.put(makeTest(T, F, {}, Object{{"hex", "2A"}}));
  auto snapshot = tx.commit();
  auto run = [&](size_t budget, CacheMode mode, bool execute) {
    Engine engine(store, snapshot, mode);
    Runner worker = runner;
    worker.memoryBytes = budget;
    registerVerification(engine, Target::native(), worker);
    auto report = verify(engine);
    EXPECT_EQ(report.ok(), budget >= 49) << json(report.value(engine, true));
    const auto &details = report.evidence.at(0).details;
    EXPECT_EQ(details.at("memory_bytes"), budget);
    auto &memory = details.at("memory").array().at(0);
    EXPECT_EQ(memory.at("budget_bytes"), budget);
    EXPECT_EQ(memory.at("peak_bytes"), budget);
    EXPECT_EQ(memory.at("allocations"), 1);
    EXPECT_EQ(engine.events("test_case"), execute ? 1u : 0u);
    EXPECT_EQ(engine.events("test_execution"), execute ? 1u : 0u);
    return report.evidence.at(0).value();
  };
  auto pass = run(49, CacheMode::Persistent, true);
  EXPECT_EQ(pass, run(49, CacheMode::Persistent, false));
  auto fail = run(48, CacheMode::Persistent, true);
  EXPECT_NE(pass, fail);
  EXPECT_EQ(fail, run(48, CacheMode::Disabled, true));
  EXPECT_EQ(pass, run(49, CacheMode::Disabled, true));
}

TEST(MemoryEvidence, LargeOwnedResultsKeepBoundedDiagnosticsAndStableDigests) {
  Store store(":memory:");
  auto tx = store.begin();
  const Input data(std::string(65536, 'X'));
  const uint64_t count = 129 * data.bytes().size(); // hex exceeds the GCV limit
  Value extend = Array{"extend", Array{"local", 3}, Array{"input_view"}};
  Value fill = Array{"each", Array{"range", 0, 129}, 0, extend};
  Value body =
      Array{"let", Array{"alloc", "bytes", count},
            Array{"let", Array{"mut", local, fill}, Array{"move", Array{"local", 1}}}};
  tx.put(makeFunction(F, {{}, Type::bytes(), input}, body));
  tx.put(makePropertyTest(P, F, 37, 1, Array{"eq", Array{"length", result}, count}, Object{},
                          &data));
  tx.put(makeTest(T, F, {}, Object{{"hex", ""}}, Object{}, TestSuite::Unit, &data));
  auto snapshot = tx.commit();
  auto run = [&](CacheMode mode, bool executed) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(2), runner);
    auto good = decode(engine.run("run_test", P).bytes);
    EXPECT_EQ(good.at("status"), "passed");
    auto mismatch = decode(engine.run("run_test", T).bytes);
    EXPECT_EQ(mismatch.at("status"), "failed");
    auto &actual = mismatch.at("details").at("actual");
    EXPECT_EQ(actual.at("omitted"), true);
    EXPECT_EQ(actual.at("length"), count);
    EXPECT_EQ(actual.at("bytes"), count);
    EXPECT_EQ(actual.at("digest"), hash("test-collection", std::string(count, 'X')).hex());
    EXPECT_LT(encode(mismatch).size(), 4096u);
    EXPECT_EQ(engine.events("test_case"), executed ? 2u : 0u);
    return Array{good, mismatch};
  };
  auto cold = run(CacheMode::Persistent, true);
  EXPECT_EQ(cold, run(CacheMode::Persistent, false));
  EXPECT_EQ(cold, run(CacheMode::Disabled, true));
}

TEST(MemoryEvidence, MissingMapKeysInSamplePredicatesProduceLocatedFailures) {
  Store store(":memory:");
  auto tx = store.begin();
  auto map = Type::map(Type::I64, Type::I64);
  tx.put(makeFunction(F, {{}, map, memory}, Array{"alloc", map.value(), 0}));
  tx.put(makePropertyTest(P, F, 35, 1, Array{"eq", Array{"get", result, 5}, 0}));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine);
  ASSERT_EQ(report.evidence.size(), 1u);
  const auto &failure = report.evidence.front();
  ASSERT_EQ(failure.status, Status::Failed);
  auto &example = failure.details.at("counterexample");
  EXPECT_EQ(example.at("reason"), "predicate_missing_key");
  EXPECT_EQ(example.at("location").at("operation"), "get");
}

TEST(MemoryEvidence, DynamicArgumentsHaveDisjointDeterministicSampleStreams) {
  auto vector = Type::vector(Type::I64);
  Signature sig{{vector, Type::I64, Type::view(vector)}, Type::I64, memory};
  auto samples = detail::samples(sig, 95, 32);
  EXPECT_EQ(samples, detail::samples(sig, 95, 32));
  // Using a descriptor width of one for the sampling stride would make
  // the extra scalar equal the first element in every nonempty random row.
  size_t checked = 0;
  for (size_t i = 5; i < samples.size(); ++i) {
    auto &row = samples[i];
    if (!row[0].array().empty()) {
      EXPECT_NE(row[0].array().front(), row[1]);
      ++checked;
    }
  }
  EXPECT_GT(checked, 20u);
}

TEST(MemoryEvidence, PropertyReadsTypedCollectionResultsAndTables) {
  Store store(":memory:");
  auto tx = store.begin();
  auto map = Type::map(Type::I64, Type::I64);
  Value contains = Array{"contains", result, 0};
  Value post =
      Array{"if", contains, Array{"eq", Array{"get", result, 0}, Array{"get_or", x, 0, 1}},
            Array{"eq", Array{"get_or", result, 0, 2}, 2}};
  tx.put(makeFunction(F, {{map}, map, memory}, Array{"move", x}));
  tx.put(makePropertyTest(P, F, 117, 32, post));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  auto report = verify(engine);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  EXPECT_EQ(engine.events("test_case"), 32u);
}

TEST(MemoryProof, AnExpandedCallSeesTheCallersLiveAllocationAndRechecksItsBody) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature sig{{}, Type::I64, memory};
  Value allocation = Array{"alloc", "bytes", 1};
  tx.put(makeFunction(G, sig, Array{"try_alloc", allocation, 1, 0}));
  tx.put(makeContract(D, G, Array{"ge", limit, 49},
                      Array{"and", Array{"eq", result, 1}, Array{"eq", peak, 49}}));
  tx.put(makeFunction(F, sig, Array{"let", allocation, Array{"call", G.str()}}));
  auto claim = [&](int returned) {
    auto law = makeContract(C, F, Array{"eq", limit, 49},
                            Array{"and", Array{"eq", result, returned},
                                  Array{"and", Array{"eq", used, 0}, Array{"eq", peak, 49}}},
                            {D});
    auto data = law.payload.object();
    data["arena_calls"] = Array{D.str()};
    return contractNode(C, data);
  };
  // Only 49 bytes are available. The caller retains its own descriptor
  // until the call returns, so this allocation must take the fallback.
  tx.put(claim(0));
  auto snapshot = tx.commit();
  auto check = [&](const Snapshot &view, CacheMode mode, Status status) {
    Engine engine(store, view, mode);
    registerVerification(engine, Target::native(), runner);
    auto law = checkObligation(engine, C);
    EXPECT_EQ(law.status, status) << json(law.value());
    EXPECT_EQ(law.details.at("expanded_obligations"), Value(Array{D.str()}));
    EXPECT_EQ(checkObligation(engine, D).status, Status::Proven);
    replay(engine, C, status == Status::Proven ? z3::unsat : z3::sat);
    return law.output;
  };
  auto cold = check(snapshot, CacheMode::Persistent, Status::Proven);
  EXPECT_EQ(cold, check(snapshot, CacheMode::Persistent, Status::Proven));
  EXPECT_EQ(cold, check(snapshot, CacheMode::Disabled, Status::Proven));
  auto bad = store.begin();
  bad.put(claim(1));
  check(bad.preview(), CacheMode::Persistent, Status::Unknown);
  // Same standalone theorem, different result when the arena is full.
  // A stale summary of the original implementation would prove C here.
  auto edit = store.begin();
  edit.put(makeFunction(G, sig, Array{"let", allocation, 1}));
  auto changed = edit.commit();
  check(changed, CacheMode::Persistent, Status::Unknown);
  check(changed, CacheMode::Disabled, Status::Unknown);
  auto data = claim(0).payload.object();
  for (auto list : {Array{}, Array{C.str()}, Array{D.str(), D.str()}}) {
    data["arena_calls"] = list;
    EXPECT_THROW(contractNode(C, data), Error);
  }
}
} // namespace
} // namespace graphc::test
