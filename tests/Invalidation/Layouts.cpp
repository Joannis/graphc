#include "../TestStore.h"
#include "graphc/API/JSON.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Component.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto L = NodeID::named("layout.error"), F = NodeID::named("layout.produce"),
           G = NodeID::named("layout.read"), H = NodeID::named("layout.call"),
           R = NodeID::named("layout.local"), S = NodeID::named("layout.other"),
           T = NodeID::named("layout.test"), M = NodeID::named("layout.exports"),
           C = NodeID::named("layout.proof"), D = NodeID::named("layout.caller-proof");
const auto small = Type::enumeration({"missing", "unknown"});
const auto large = Type::record({{"code", Type::I64}, {"retry", Type::Bool}});
const auto ref = typeRef(L);
const Signature scalar{{}, Type::I64};
const Value call = Array{"call", F.str()}, arg = Array{"arg", 0}, result = Array{"result"};

Node shared(NodeID id, Array params, Value returns, Value body) {
  return functionNode(id, Object{{"interface", Object{{"params", std::move(params)},
                                                      {"result", std::move(returns)}}},
                                 {"effects", Array{}},
                                 {"body", std::move(body)}});
}

TEST(Layouts, CollectionElementChangesRecheckBorrowedAliasesAndTheirCallers) {
  Store store(":memory:");
  auto tx = store.begin();
  auto alias = [](NodeID id, std::string name, NodeID target) {
    return typeNode(
        id, Object{{"format", "graphc.type/2"}, {"layout", Object{{name, typeRef(target)}}}});
  };
  auto memoryFn = [](NodeID id, NodeID param, Value body) {
    return functionNode(id, Object{{"interface", Object{{"params", Array{typeRef(param)}},
                                                        {"result", "i64"}}},
                                   {"effects", Array{"memory"}},
                                   {"body", std::move(body)}});
  };
  // Resolve the outer loans before creating the named collection.
  tx.put(alias(S, "view", R));
  tx.put(alias(H, "mut", R));
  tx.put(alias(R, "vector", L));
  tx.put(makeType(L, Type::I64));
  tx.put(memoryFn(F, S, Array{"length", arg}));
  tx.put(memoryFn(G, H, Array{"call", F.str(), Array{"borrow", arg}}));
  tx.put(makeTest(T, G, {Value(Array{})}, 0));
  auto initial = tx.commit();
  Engine first(store, initial);
  registerVerification(first, Target::native(), runner);
  ASSERT_TRUE(verify(first).ok());
  EXPECT_EQ(runner.execute(first, G, {Value(Array{1, 2})}), Value(2));
  auto before = first.run("compile", F).output;
  auto edit = store.begin();
  edit.put(makeType(L, large));
  auto changed = edit.commit();
  auto check = [&](CacheMode mode, bool ran) {
    Engine engine(store, changed, mode);
    registerVerification(engine, Target::native(), runner);
    auto report = verify(engine);
    EXPECT_TRUE(report.ok()) << json(report.value(engine, true));
    EXPECT_EQ(engine.events("test_execution"), ran ? 1u : 0u);
    EXPECT_EQ(readSignature(changed, F).parameters.at(0), Type::view(Type::vector(large)));
    EXPECT_THROW(runner.execute(engine, G, {Value(Array{1, 2})}), Error);
    EXPECT_EQ(
        runner.execute(engine, G, {Value(Array{Object{{"code", 12}, {"retry", true}}})}),
        Value(1));
    return engine.run("compile", F).output;
  };
  auto after = check(CacheMode::Persistent, true);
  EXPECT_NE(after, before);
  EXPECT_EQ(after, check(CacheMode::Persistent, false));
  EXPECT_EQ(after, check(CacheMode::Disabled, true));
  auto invalid = store.begin();
  invalid.put(makeType(R, Type::I64));
  auto rejected = invalid.preview();
  EXPECT_THROW(readSignature(rejected, F), Error);
}

TEST(Layouts, SharedNestedReferencesAreTransparentInTheInterfaceAndConstructors) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeType(L, small));
  Value item = Object{{"record", Object{{"ref", ref}, {"value", "i64"}}}};
  Value pair = Object{{"array", item}, {"length", 2}};
  Value data = Object{{"ref", "missing"}, {"value", 42}};
  Array literal{data, data};
  tx.put(shared(F, {pair}, pair, arg));
  tx.put(shared(G, {}, pair, Array{"call", F.str(), Array{"literal", pair, literal}}));
  auto snapshot = tx.commit();
  auto expected = Type::array(Type::record({{"ref", small}, {"value", Type::I64}}), 2);
  EXPECT_EQ(readSignature(snapshot, F), (Signature{{expected}, expected}));
  EXPECT_EQ(readSignature(snapshot, G).result, expected);
  EXPECT_THROW(Signature::fromPayload(snapshot.at(F).payload), Error);
  EXPECT_EQ(snapshot.at(F).dependencies,
            (std::vector<Dependency>{{L, DependencyKind::Layout}}));
  EXPECT_EQ(snapshot.at(G).dependencies.size(), 2u);
  EXPECT_EQ(snapshot.incoming(L).size(), 2u);
  EXPECT_THROW(checkPostcondition(Array{"eq", result, Array{"literal", pair, literal}},
                                  readSignature(snapshot, F)),
               Error);
  for (auto level : {0, 2}) {
    Engine engine(store, snapshot);
    registerVerification(engine, Target::native(level), runner);
    EXPECT_TRUE(verifyTarget(engine, L).ok());
    EXPECT_EQ(decode(engine.run("type_layout", L).bytes), small.value());
    EXPECT_EQ(runner.execute(engine, F, {Value(literal)}), Value(literal));
    EXPECT_EQ(runner.execute(engine, G, {}), Value(literal));
  }
}

TEST(Layouts, InvalidDeclarationsMissingEdgesAndExpansionLimitsFailClosed) {
  Store store(":memory:");
  auto tx = store.begin();
  auto use = shared(F, {ref}, ref, arg);
  tx.put(use);
  auto reject = [&] {
    Engine engine(store, tx.preview());
    registerVerification(engine, Target::native(), runner);
    EXPECT_THROW(engine.run("type_check", F), Error);
    EXPECT_THROW(engine.run("compile", F), Error);
    EXPECT_FALSE(verify(engine).ok());
  };
  tx.put(Node(L, NodeKind::Type, Object{}));
  reject();
  tx.put(Node(L, NodeKind::Type, Object{{"format", "graphc.type/2"}, {"layout", "i64"}}));
  reject();
  tx.put(Node(L, NodeKind::Type, Object{{"format", "graphc.type/1"}, {"layout", ref}},
              {{L, DependencyKind::Layout}}));
  reject();
  tx.put(Node(L, NodeKind::Type, makeType(L, small).payload, {{L, DependencyKind::Layout}}));
  reject();
  tx.put(makeType(L, large));
  tx.put(Node(F, NodeKind::Function, use.payload)); // missing layout edge
  reject();
  tx.put(Node(F, NodeKind::Function, use.payload, {{L, DependencyKind::Implementation}}));
  reject();
  tx.put(shared(F, {Object{{"array", ref}, {"length", 33}}}, "i64", 0));
  reject();
  Value nested = ref;
  for (size_t i = 0; i < MaxTypeDepth; ++i)
    nested = Object{{"array", nested}, {"length", 1}};
  tx.put(shared(F, {nested}, nested, arg));
  reject();
  tx.put(makeType(L, Type::Bool));
  Engine good(store, tx.preview());
  registerVerification(good, Target::native(), runner);
  EXPECT_TRUE(verify(good).ok());

  auto other = store.begin();
  other.put(makeConstant(L, Type::I64, 42));
  other.put(use);
  Engine invalid(store, other.preview());
  registerVerification(invalid, Target::native(), runner);
  EXPECT_FALSE(verify(invalid).ok());
}

const auto leaf = NodeID::named("layout.leaf"), inner = NodeID::named("layout.inner");

Node composite(NodeID id, Value shape) {
  return typeNode(
      id, Object{{"format", TypeDefinition::Composite}, {"layout", std::move(shape)}});
}

TEST(Layouts, ForwardReferenceCanGiveABorrowedRecordItsFirstOwnedField) {
  Store store(":memory:");
  auto tx = store.begin();
  Value record = Object{{"record", Object{{"items", typeRef(leaf)}, {"name", "i64"}}}};
  tx.put(composite(S, Object{{"view", record}}));
  tx.put(makeType(leaf, Type::vector(Type::I64)));
  tx.put(functionNode(
      F, Object{{"interface", Object{{"params", Array{typeRef(S)}}, {"result", "i64"}}},
                {"effects", Array{"memory"}},
                {"body", Array{"length", Array{"field", arg, "items"}}}}));
  auto data = [](Array items) -> Value {
    return Object{{"items", std::move(items)}, {"name", 1}};
  };
  tx.put(makeTest(T, F, {data({})}, 0));
  auto start = tx.commit();
  Engine initial(store, start);
  registerVerification(initial, Target::native(), runner);
  ASSERT_TRUE(verify(initial).ok());
  EXPECT_EQ(runner.execute(initial, F, {data({1, 2})}), 2);

  auto edit = store.begin();
  edit.put(makeType(leaf, Type::vector(Type::string())));
  auto changed = edit.commit();
  auto check = [&](CacheMode mode, size_t executions) {
    Engine engine(store, changed, mode);
    registerVerification(engine, Target::native(), runner);
    auto report = verify(engine);
    EXPECT_TRUE(report.ok()) << json(report.value(engine, true));
    EXPECT_EQ(engine.events("test_execution"), executions);
    EXPECT_EQ(runner.execute(engine, F, {data({"a", "bc"})}), 2);
    EXPECT_THROW(runner.execute(engine, F, {data({1, 2})}), Error);
    return engine.run("compile", F).output;
  };
  auto after = check(CacheMode::Persistent, 1);
  EXPECT_EQ(after, check(CacheMode::Persistent, 0));
  EXPECT_EQ(after, check(CacheMode::Disabled, 1));

  // With no owned field left, the record is inline and cannot be borrowed.
  auto invalid = store.begin();
  invalid.put(makeType(leaf, Type::I64));
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, invalid.preview(), mode);
    registerVerification(engine, Target::native(), runner);
    EXPECT_THROW(engine.run("compile", F), Error);
    EXPECT_FALSE(verify(engine).ok());
  }
  EXPECT_EQ(runner.execute(initial, F, {data({3})}), 1);
}

TEST(Layouts, ABoxedRecordTakesOneLaneEvenBeforeItsFieldReferencesAreResolved) {
  Store store(":memory:");
  auto tx = store.begin();
  Object fields{{"nested", Object{{"record", Object{{"a", typeRef(leaf)}, {"b", "bool"}}}}}};
  for (size_t i = 1; i < MaxSlots; ++i)
    fields.emplace("field" + std::to_string(i), "i64");
  tx.put(composite(S, Object{{"record", fields}}));
  tx.put(makeType(leaf, Type::string()));
  EXPECT_TRUE(readLayout(tx.preview(), S).owner());
  tx.put(makeType(leaf, Type::Bool));
  EXPECT_THROW(readLayout(tx.preview(), S), Error);
}

Snapshot seed(Store &store, bool paged, bool nested) {
  auto tx = store.begin();
  if (paged)
    for (size_t i = 0; i < 1024; ++i)
      tx.put(Node(NodeID::named("pad" + std::to_string(i)), NodeKind::Environment, Object{}));
  if (nested) {
    tx.put(makeType(leaf, small));
    tx.put(composite(inner, Object{{"array", typeRef(leaf)}, {"length", 2}}));
    tx.put(composite(
        L, Object{{"record", Object{{"a", typeRef(inner)}, {"b", typeRef(inner)}}}}));
  } else {
    tx.put(makeType(L, small));
  }
  tx.put(shared(F, {}, Object{{"ok", "i64"}, {"error", ref}}, Array{"ok", ref, 42}));
  tx.put(makeFunction(G, scalar,
                      Array{"let", call,
                            Array{"assert", Array{"is_ok", Array{"local", 0}},
                                  Array{"unwrap", Array{"local", 0}}}}));
  tx.put(makeFunction(H, scalar, Array{"call", G.str()}));
  tx.put(makeFunction(R, scalar, Array{"unwrap", Array{"ok", ref, 7}}));
  tx.put(makeFunction(S, scalar, Array{"call", R.str()}));
  tx.put(makeTest(T, H, {}, 42, Object{}, TestSuite::Integration));
  tx.put(makeTest(NodeID::named("unrelated"), NodeID::named("fixed"), {}, 8));
  tx.put(makeFunction(NodeID::named("fixed"), scalar, 8));
  tx.put(makeContract(
      C, F, true,
      Array{"and", Array{"is_ok", result}, Array{"eq", Array{"unwrap", result}, 42}}));
  tx.put(makeContract(D, G, true, Array{"eq", result, 42}, {C}));
  return tx.commit();
}

using Objects = std::map<NodeID, Digest>;
Objects artifacts(Engine &engine) {
  Objects objects;
  for (auto &unit : compileUnits(engine, {}, 3))
    objects[unit.id] = unit.digest;
  return objects;
}

Array evidence(const Report &report) {
  Array rows;
  for (const auto &observation : report.evidence)
    rows.push_back(observation.value());
  return rows;
}

TEST(Layouts, ElementSignednessChangesAnUneditedCastAndItsCallers) {
  Store store(":memory:");
  Value item = Array{"cast", ref, 255};
  Value list = Array{"vector", ref, 3, item};
  auto seed = store.begin();
  seed.put(makeType(L, Type::I8));
  seed.put(shared(F, {}, Object{{"vector", ref}, {"capacity", 3}}, list));
  seed.put(makeFunction(G, scalar, Array{"cast", "i64", Array{"at", call, 0}}));
  seed.put(makeFunction(H, scalar, Array{"call", G.str()}));
  seed.put(makeFunction(R, scalar, Array{"cast", "i64", Array{"at", list, 0}}));
  seed.put(makeTest(T, H, {}, -1));
  seed.put(makeContract(C, R, true, Array{"eq", result, -1}));
  auto original = seed.commit();
  auto check = [&](Snapshot view, int64_t expected, bool reuse) {
    Engine cached(store, view), fresh(store, view, CacheMode::Disabled);
    for (auto *engine : {&cached, &fresh}) {
      registerVerification(*engine, Target::native(), runner);
      EXPECT_EQ(verify(*engine).ok(), expected == -1);
      EXPECT_EQ(runner.execute(*engine, H, {}), expected);
      EXPECT_EQ(runner.execute(*engine, R, {}), expected);
    }
    for (auto id : {F, G, H, R}) {
      EXPECT_EQ(view.at(id).revision, original.at(id).revision);
      for (auto query : {"type_check", "mlir", "compile"})
        EXPECT_EQ(cached.run(query, id).output, fresh.run(query, id).output);
    }
    EXPECT_EQ(evidence(verify(cached)), evidence(verify(fresh)));
    EXPECT_GT(fresh.stats("type_check").executions, 0u);
    if (reuse)
      EXPECT_EQ(statistics(cached).at("query_executions"), 0);
    else
      EXPECT_GT(cached.stats("type_check").executions, 0u);
  };
  check(original, -1, false);
  for (Type t : {Type::U8, Type::I16, Type::F32, Type::I8}) {
    auto edit = store.begin();
    edit.put(makeType(L, t));
    auto view = edit.commit();
    check(view, t == Type::I8 ? -1 : 255, t == Type::I8);
    check(view, t == Type::I8 ? -1 : 255, true);
  }
}

void invalidate(bool paged, bool nested = false) {
  TemporaryStore tmp;
  Objects before;
  Digest callerIR;
  {
    Store store(tmp.file);
    Engine cold(store, seed(store, paged, nested));
    registerVerification(cold, Target::native(), runner);
    before = artifacts(cold);
    callerIR = cold.run("mlir", G).output;
    auto report = verify(cold, Policy::Default, 3);
    ASSERT_TRUE(report.ok()) << json(report.value(cold, true));
    ASSERT_EQ(before.size(), 6u);
  }
  Store store(tmp.file);
  const auto base = store.head();
  auto tx = store.begin();
  auto edited = nested ? leaf : L;
  tx.put(makeType(edited, large));
  auto snapshot = tx.preview();
  EXPECT_THROW(authorize(base, snapshot, Access::Implementation), Error);
  EXPECT_EQ(snapshot.group(NodeKind::Function).digest, base.group(NodeKind::Function).digest);
  EXPECT_NE(snapshot.at(edited).fingerprint(DependencyKind::Layout),
            base.at(edited).fingerprint(DependencyKind::Layout));
  if (nested) {
    EXPECT_EQ(snapshot.at(L).revision, base.at(L).revision);
    EXPECT_EQ(snapshot.at(L).dependencies,
              (std::vector<Dependency>{{inner, DependencyKind::Layout}}));
    EXPECT_NE(readLayout(snapshot, L), readLayout(base, L));
  }
  auto old = base.resolved(), changed = snapshot.resolved();
  for (auto id : {F, G, H, R, S})
    EXPECT_NE(old.at(id), changed.at(id));
  Engine engine(store, snapshot);
  registerVerification(engine, Target::native(), runner);
  auto updated = artifacts(engine);
  auto report = verify(engine, Policy::Default, 3);
  ASSERT_TRUE(report.ok()) << json(report.value(engine, true));
  EXPECT_EQ(engine.events("objects_carried"), paged ? 3u : 0u);
  EXPECT_EQ(engine.events("type_checks_carried"), paged ? 3u : 0u);
  EXPECT_EQ(engine.stats("type_layout").executions, nested ? 3u : 1u);
  EXPECT_EQ(engine.stats("type_check").executions, 3u);
  EXPECT_EQ(engine.stats("run_test").executions, 1u);
  EXPECT_EQ(engine.stats("verify_contract").executions, 2u);
  EXPECT_NE(updated.at(F), before.at(F));
  // The target may ignore unobserved trailing return slots, and emit the
  // same bytes for G. Its declared callee ABI must still have changed.
  EXPECT_NE(engine.run("mlir", G).output, callerIR);
  EXPECT_EQ(updated.at(H), before.at(H));
  EXPECT_EQ(updated.at(S), before.at(S));
  EXPECT_EQ(runner.execute(engine, H, {}), 42);
  EXPECT_EQ(runner.execute(engine, S, {}), 7);
  Engine fresh(store, snapshot, CacheMode::Disabled);
  registerVerification(fresh, Target::native(), runner);
  EXPECT_EQ(updated, artifacts(fresh));
  EXPECT_EQ(evidence(report), evidence(verify(fresh)));
  Engine warm(store, tx.commit());
  registerVerification(warm, Target::native(), runner);
  EXPECT_EQ(updated, artifacts(warm));
  EXPECT_EQ(evidence(report), evidence(verify(warm)));
  EXPECT_EQ(statistics(warm).at("query_executions"), 0);

  auto undo = store.begin();
  undo.put(makeType(edited, small, Object{{"name", "renamed"}}));
  Engine restored(store, undo.commit());
  registerVerification(restored, Target::native(), runner);
  EXPECT_EQ(before, artifacts(restored));
  EXPECT_TRUE(verify(restored).ok());
  EXPECT_EQ(statistics(restored).at("query_executions"), 0);
}
TEST(Layouts, LayoutChangeRechecksDirectCallersAcrossRestarts) { invalidate(false); }
TEST(Layouts, PagedFunctionAndObjectSummariesTrackResolvedABIs) { invalidate(true); }

TEST(Layouts, NestedLayoutChangeTracksTheResolvedABIAndBodyOnlyUses) {
  invalidate(false, true);
  invalidate(true, true);
}

TEST(Layouts, NestedEdgesAreExactAndInvalidCyclesHaveStableGroupFingerprints) {
  Store store(":memory:");
  auto tx = store.begin();
  const auto one = [](NodeID id) { return Object{{"array", typeRef(id)}, {"length", 1}}; };
  auto outer = composite(L, one(inner));
  EXPECT_THROW(composite(L, typeRef(inner)), Error);
  EXPECT_THROW(composite(L, small.value()), Error);
  EXPECT_THROW(
      typeNode(L, Object{{"format", TypeDefinition::Format}, {"layout", one(inner)}}), Error);
  tx.put(makeType(leaf, small));
  tx.put(makeType(inner, small));
  for (auto edges : std::vector<std::vector<Dependency>>{
           {},
           {{inner, DependencyKind::Resource}},
           {{inner, DependencyKind::Layout}, {leaf, DependencyKind::Layout}}}) {
    tx.put(Node(L, NodeKind::Type, outer.payload, edges));
    EXPECT_THROW(readLayout(tx.preview(), L), Error);
  }
  tx.put(outer);
  tx.put(
      composite(inner, Object{{"record", Object{{"tail", ref}, {"value", typeRef(leaf)}}}}));
  auto recursive = tx.commit();
  auto before = recursive.resolved();
  EXPECT_EQ(before, store.head().resolved());
  EXPECT_THROW(readLayout(recursive, L), Error);
  Engine invalid(store, recursive);
  registerVerification(invalid, Target::native(), runner);
  auto report = verify(invalid);
  EXPECT_FALSE(report.ok());
  ASSERT_EQ(report.diagnostics.size(), 2u);
  EXPECT_EQ(report.diagnostics[0].at("error"), "type");
  auto change = store.begin();
  change.put(makeType(leaf, large));
  auto after = change.preview().resolved();
  EXPECT_NE(after.at(L), before.at(L));
  EXPECT_NE(after.at(inner), before.at(inner));

  change.put(composite(inner, one(inner)));
  EXPECT_THROW(readLayout(change.preview(), inner), Error);
}

TEST(Layouts, LinkedDepthIsCheckedOnTheExpandedShape) {
  Store store(":memory:");
  auto tx = store.begin();
  auto id = [](unsigned i) { return NodeID::named("nest." + std::to_string(i)); };
  tx.put(makeType(id(0), Type::I64));
  for (unsigned i = 1; i <= 256; ++i)
    tx.put(composite(id(i), Object{{"array", typeRef(id(i - 1))}, {"length", 1}}));
  auto graph = tx.preview();
  EXPECT_EQ(readLayout(graph, id(8)).depth(), MaxTypeDepth);
  EXPECT_THROW(readLayout(graph, id(9)), Error);
  EXPECT_THROW(readLayout(graph, id(256)), Error);
  Engine engine(store, graph, CacheMode::Disabled);
  registerSemantics(engine);
  EXPECT_THROW(engine.run("type_layout", id(256)), Error);
  EXPECT_EQ(decode(engine.run("type_layout", id(8)).bytes), readLayout(graph, id(8)).value());
  tx.put(makeType(id(0), Type::array(Type::I64, 1)));
  EXPECT_THROW(readLayout(tx.preview(), id(8)), Error);

  tx.put(makeType(id(0), Type::I64));
  tx.put(composite(id(8), Object{{"vector", typeRef(id(7))}}));
  tx.put(composite(id(9), Object{{"view", typeRef(id(8))}}));
  EXPECT_EQ(readLayout(tx.preview(), id(9)).depth(), MaxTypeDepth + 1);
}

TEST(Layouts, EquivalentRedirectStopsAtLayoutOutputAndComponentFollowsNewEdges) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeType(leaf, small));
  tx.put(makeType(inner, small));
  auto point = [](NodeID id) {
    return composite(L, Object{{"record", Object{{"ref", typeRef(id)}}}});
  };
  auto shape = Type::record({{"ref", small}});
  tx.put(point(leaf));
  tx.put(shared(F, {ref}, ref, arg));
  tx.put(Module{{{"entry", Export{F, Signature{{shape}, shape}}}}}.node(M));
  Engine cold(store, tx.commit());
  registerVerification(cold, Target::native(), runner);
  ASSERT_TRUE(verify(cold).ok());
  auto objects = artifacts(cold);
  auto redirect = store.begin();
  redirect.put(point(inner));
  auto next = redirect.commit();
  Engine current(store, next);
  registerVerification(current, Target::native(), runner);
  ASSERT_TRUE(verify(current).ok());
  EXPECT_EQ(artifacts(current), objects);
  EXPECT_EQ(current.stats("type_layout").unchangedOutputs, 1u);
  EXPECT_EQ(current.stats("type_check").executions, 0u);
  EXPECT_EQ(current.stats("compile").executions, 0u);
  auto subset = moduleSnapshot(next, M);
  EXPECT_FALSE(subset.find(leaf));
  EXPECT_TRUE(subset.find(inner));
  EXPECT_EQ(subset.size(), 4u);
  EXPECT_EQ(readLayout(subset, L), shape);
  Engine package(store, subset);
  registerVerification(package, Target::native(), runner);
  EXPECT_TRUE(verify(package).ok());
  Value value = Object{{"ref", "unknown"}};
  EXPECT_EQ(runner.execute(package, F, {value}), value);
}

TEST(Layouts, AChangedLayoutCanInvalidateAnUneditedCaller) {
  Store store(":memory:");
  auto tx = store.begin();
  for (size_t i = 0; i < 1024; ++i)
    tx.put(Node(NodeID::named("pad" + std::to_string(i)), NodeKind::Environment, Object{}));
  tx.put(makeType(L, small));
  tx.put(shared(F, {ref}, "i64", 42));
  tx.put(makeFunction(G, scalar,
                      Array{"call", F.str(), Array{"literal", small.value(), "missing"}}));
  Engine cold(store, tx.commit());
  registerVerification(cold, Target::native(), runner);
  EXPECT_TRUE(verify(cold).ok());
  EXPECT_EQ(artifacts(cold).size(), 2u);
  auto change = store.begin();
  change.put(makeType(L, Type::enumeration({"unknown", "missing"})));
  auto next = change.preview();
  EXPECT_FALSE(next.at(G).dependencies.empty());
  Engine incremental(store, next), fresh(store, next, CacheMode::Disabled);
  for (auto *engine : {&incremental, &fresh}) {
    registerVerification(*engine, Target::native(), runner);
    EXPECT_THROW(artifacts(*engine), Error);
  }
  auto rejected = verify(incremental);
  ASSERT_FALSE(rejected.ok());
  ASSERT_EQ(rejected.diagnostics.size(), 1u);
  EXPECT_EQ(rejected.diagnostics[0].at("node"), G.str());
  EXPECT_EQ(rejected.diagnostics, verify(fresh).diagnostics);
}

TEST(Layouts, ComponentIncludesTheDefinitionAndChecksTheResolvedExport) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeType(L, small));
  tx.put(shared(F, {ref}, ref, arg));
  tx.put(shared(G, {ref}, ref, arg));
  tx.put(Module{{{"entry", Export{F, Signature{{small}, small}}}}}.node(M));
  auto snapshot = tx.commit();
  auto component = moduleSnapshot(snapshot, M);
  EXPECT_EQ(component.size(), 3u);
  EXPECT_TRUE(component.find(L));
  EXPECT_FALSE(component.find(G));
  Engine engine(store, component);
  registerVerification(engine, Target::native(), runner);
  EXPECT_TRUE(verify(engine).ok());
  EXPECT_EQ(runner.execute(engine, F, {"unknown"}), "unknown");
  auto change = store.begin();
  change.put(makeType(L, large));
  auto updated = change.preview();
  EXPECT_THROW(publicExports(updated), Error);
  Engine stale(store, updated);
  registerVerification(stale, Target::native(), runner);
  EXPECT_FALSE(verify(stale).ok());
}
} // namespace
} // namespace graphc::test
