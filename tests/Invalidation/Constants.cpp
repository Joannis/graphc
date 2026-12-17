#include "../TestStore.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Component.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>
#include <sqlite3.h>

namespace graphc::test {
namespace {

const Runner runner{GRAPHC_RUNNER};
const auto K = NodeID::named("shared"), F = NodeID::named("double"), G = NodeID::named("inc"),
           H = NodeID::named("call"), U = NodeID::named("other"), M = NodeID::named("module"),
           T = NodeID::named("integration"), C = NodeID::named("claim"),
           D = NodeID::named("assumption");
const Signature sig{{}, Type::I64};
const Value readK = Array{"const", K.str()}, result = Array{"result"};

TEST(Constants, StructuralValuesHaveOneResourceEdgeAndMatchTheirLiteral) {
  Store store(":memory:");
  auto tx = store.begin();
  const auto tag = Type::enumeration({"call", "const", "assert"});
  const auto type =
      Type::result(Type::record({{"valid", Type::Bool}, {"value", tag}}), Type::I64);
  const Value data = Object{{"ok", Object{{"value", "const"}, {"valid", true}}}};
  auto constant = makeConstant(K, type, data);
  auto copy = makeConstant(U, type, data, Object{{"name", "copy"}});
  EXPECT_EQ(constant.revision, copy.revision);
  EXPECT_EQ(Constant::parse(constant.payload).type, type);
  EXPECT_THROW(makeConstant(K, type, true), Error);
  EXPECT_THROW(makeConstant(K, Type::Bool, 1), Error);
  tx.put(constant);
  auto fn = makeFunction(F, {{}, type}, Array{"if", true, readK, readK});
  ASSERT_EQ(fn.dependencies, (std::vector<Dependency>{{K, DependencyKind::Resource}}));
  tx.put(fn);
  auto matches = Array{"eq", result, Array{"literal", type.value(), data}};
  tx.put(makeContract(C, F, true, matches));
  tx.put(makePropertyTest(T, F, 1, 3, matches));
  Engine engine(store, tx.commit());
  registerVerification(engine, Target::native(), runner);
  EXPECT_TRUE(verify(engine).ok());
  auto typed = engine.run("type_check", F);
  auto body = Function::deserialize(typed.bytes).body;
  EXPECT_EQ(body.inputs.at(1).target, K);
  EXPECT_EQ(body.inputs.at(1).op, Op::Constant);
  EXPECT_EQ(body.inputs.at(1).type, type);
  Engine inspect(store, engine.view(), CacheMode::Inspect);
  registerSemantics(inspect);
  auto trace = inspect.explain("type_check", F);
  ASSERT_TRUE(trace.record);
  EXPECT_EQ(trace.record->trace.size(), 2u);
  EXPECT_EQ(runner.execute(engine, F, {}), data);
  EXPECT_EQ(compileUnits(engine, F).size(), 1u);
  EXPECT_THROW(checkPredicate(Array{"eq", readK, result}, {{}, type}, true), Error);
  EXPECT_THROW(checkPredicate(Array{"eq", readK, readK}, {{}, type}, false), Error);
}

TEST(Constants, RejectWrongKindsFormatsAndForgedEdgesEvenOnTheLowLevelPath) {
  Store store(":memory:");
  auto tx = store.begin();
  auto fn = makeFunction(F, sig, readK);
  auto data = makeConstant(K, Type::I64, 7);
  tx.put(fn);
  auto reject = [&] {
    Engine engine(store, tx.preview());
    registerSemantics(engine);
    EXPECT_THROW(engine.run("type_check", F), Error);
  };
  tx.put(Node(K, NodeKind::Type, data.payload));
  reject();
  tx.put(Node(K, NodeKind::Constant, data.payload, {{F, DependencyKind::Implementation}}));
  reject();
  tx.put(Node(K, NodeKind::Constant, Object{{"value", 7}}));
  reject();
  auto corrupt = data.payload.object();
  corrupt["format"] = "graphc.constant/2";
  tx.put(Node(K, NodeKind::Constant, corrupt));
  reject();
  for (auto &node : makeFixture(K, Input("data")))
    tx.put(node);
  reject();
  tx.put(data);
  tx.put(Node(F, NodeKind::Function, fn.payload));
  reject();
  tx.put(Node(F, NodeKind::Function, fn.payload, {{K, DependencyKind::Implementation}}));
  reject();
  tx.put(makeFunction(F, sig, Array{"const", K.str(), 1}));
  reject();
  tx.put(fn);
  tx.put(makeTest(T, F, {}, 7, Object{}, TestSuite::Integration));
  Engine engine(store, tx.preview());
  registerVerification(engine, Target::native(), runner);
  EXPECT_FALSE(verify(engine, Policy::Release).ok());
  EXPECT_EQ(engine.events("test_execution"), 0u);
}

TEST(Constants, ComponentIncludesSharedDataWithoutPullingInItsOtherReaders) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeConstant(K, Type::I64, 21));
  tx.put(makeFunction(F, sig, readK));
  tx.put(makeFunction(H, sig, Array{"add", Array{"call", F.str()}, readK}));
  tx.put(makeFunction(U, sig, readK));
  tx.put(makeTest(T, H, {}, 42, Object{}, TestSuite::Integration));
  tx.put(Module{{{"entry", Export{H, sig}}}}.node(M));
  auto selected = moduleSnapshot(tx.preview(), M);
  EXPECT_EQ(componentRoot(selected), M);
  EXPECT_EQ(selected.size(), 5u);
  EXPECT_FALSE(selected.find(U));
  EXPECT_EQ(selected.incoming(K).size(), 2u);
  Engine engine(store, selected);
  registerVerification(engine, Target::native(), runner);
  EXPECT_TRUE(verify(engine, Policy::Release).ok());
  tx.put(testNode(T, Object{{"subject", H.str()},
                            {"args", Array{}},
                            {"expected", 42},
                            {"input", FixtureRef{K, hash("input-bytes", "raw")}.value()}}));
  EXPECT_THROW(moduleSnapshot(tx.preview(), M), Error);
  tx.put(makeTest(T, H, {}, 42));
  tx.put(Node(K, NodeKind::Constant, Object{}));
  EXPECT_THROW(moduleSnapshot(tx.preview(), M), Error);
}

Snapshot seed(Store &store, bool paged) {
  auto tx = store.begin();
  if (paged)
    for (int i = 0; i < 1024; ++i)
      tx.put(Node(NodeID::named(std::to_string(i)), NodeKind::Type, Object{}));
  tx.put(makeConstant(K, Type::I64, 21));
  tx.put(makeFunction(F, sig, Array{"add", readK, readK}));
  tx.put(makeFunction(G, sig, Array{"add", readK, 1}));
  tx.put(makeFunction(H, sig, Array{"call", F.str()}));
  tx.put(makeFunction(U, sig, 3));
  tx.put(makeTest(T, H, {}, 42, Object{}, TestSuite::Integration));
  tx.put(makeTest(NodeID::named("check g"), G, {}, 22));
  tx.put(makeTest(NodeID::named("check u"), U, {}, 3));
  tx.put(makeContract(C, F, true, Array{"eq", result, 42}));
  tx.put(makeContract(D, H, true, Array{"eq", result, 42}, {C}));
  tx.put(makeContract(NodeID::named("claim u"), U, true, Array{"eq", result, 3}));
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

const auto errorType = NodeID::named("error"), packet = NodeID::named("packet");

Node declared(NodeID id, Value descriptor, Value value) {
  return constantNode(id, Object{{"format", Constant::Linked},
                                 {"resources", Object{{"type", std::move(descriptor)},
                                                      {"value", std::move(value)}}}});
}

Node packetType(Value success) {
  return typeNode(packet, Object{{"format", TypeDefinition::Composite},
                                 {"layout", Object{{"ok", std::move(success)},
                                                   {"error", typeRef(errorType)}}}});
}

TEST(Constants, UnusedTypedDeclarationsResolveInTheCurrentSnapshotAndRejectForgedEdges) {
  Store store(":memory:");
  auto tx = store.begin();
  Value data = Object{{"ok", 42}};
  auto constant = declared(K, typeRef(packet), data);
  auto tag = Type::enumeration({"missing", "unknown"});
  auto expected = Type::result(Type::I64, tag);
  EXPECT_EQ(constant.dependencies,
            (std::vector<Dependency>{{packet, DependencyKind::Layout}}));
  EXPECT_THROW(declared(K, expected.value(), data), Error);
  EXPECT_THROW(Constant::parse(constant.payload), Error);
  auto invalid = constant.payload.object();
  invalid["format"] = Constant::Format;
  EXPECT_THROW(constantNode(K, invalid), Error);
  tx.put(constant);
  tx.put(packetType("i64"));
  tx.put(makeType(errorType, tag));
  tx.put(Node(U, NodeKind::Constant, Object{{"opaque", 12}}));
  auto snapshot = tx.commit();
  EXPECT_EQ(readConstant(snapshot, K).type, expected);
  Engine cold(store, snapshot);
  registerVerification(cold, Target::native(), runner);
  auto report = verify(cold);
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report.checked, 3u);
  EXPECT_TRUE(verifyTarget(cold, K).ok());
  EXPECT_EQ(decode(cold.run("constant_value", K).bytes),
            makeConstant(K, expected, data).payload);
  EXPECT_EQ(cold.stats("constant_value").executions, 1u);
  auto reject = [&](const Snapshot &bad) {
    Engine cached(store, bad), fresh(store, bad, CacheMode::Disabled);
    registerVerification(cached, Target::native(), runner);
    registerVerification(fresh, Target::native(), runner);
    auto errors = verify(cached).diagnostics;
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors.at(0).at("node"), K.str());
    EXPECT_EQ(errors, verify(fresh).diagnostics);
  };
  auto edit = store.begin();
  edit.put(packetType("bool"));
  reject(edit.preview());
  edit.put(packetType("i64"));
  for (auto edges : std::vector<std::vector<Dependency>>{
           {},
           {{packet, DependencyKind::Resource}},
           {{packet, DependencyKind::Layout}, {errorType, DependencyKind::Layout}}}) {
    edit.put(Node(K, NodeKind::Constant, constant.payload, edges));
    reject(edit.preview());
  }
  edit.put(Node(K, NodeKind::Constant, invalid, constant.dependencies));
  reject(edit.preview());
  EXPECT_EQ(readConstant(snapshot, K).value, data);
}

TEST(Constants, EnumerationIsLocalAndCannotReplaceLookupOnlyValidation) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto tx = store.begin();
  tx.put(makeConstant(K, Type::I64, 42));
  tx.put(Node(U, NodeKind::Constant, Object{{"value", "opaque"}}));
  auto snapshot = tx.commit();
  auto check = [&](CacheMode mode) {
    Engine engine(store, snapshot, mode);
    registerVerification(engine, Target::native(), runner);
    return verify(engine);
  };
  sqlite3 *db = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &db), SQLITE_OK);
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection(db, sqlite3_close);
  auto alter = [&](const char *sql) {
    EXPECT_EQ(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), SQLITE_OK);
    return sqlite3_changes(db);
  };
  EXPECT_FALSE(check(CacheMode::LookupOnly).ok());
  EXPECT_EQ(alter("DELETE FROM result_index"), 0);
  EXPECT_TRUE(check(CacheMode::Persistent).ok());
  EXPECT_EQ(check(CacheMode::LookupOnly).checked, 1u);
  EXPECT_EQ(alter("DELETE FROM query_results"), 1);
  EXPECT_FALSE(check(CacheMode::LookupOnly).ok());
  EXPECT_TRUE(check(CacheMode::Persistent).ok());
  EXPECT_EQ(alter("UPDATE result_index SET data=X'00'"), 1);
  EXPECT_THROW(check(CacheMode::LookupOnly), Error);
  EXPECT_THROW(check(CacheMode::Persistent), Error);
  EXPECT_TRUE(check(CacheMode::Disabled).ok());
}

TEST(Constants, PagedCatalogTracksTypeChangesBehindAConstantOnlyReader) {
  TemporaryStore tmp;
  auto mark = Type::enumeration({"io", "format"});
  auto expanded = Type::record({{"code", Type::I64}, {"retry", Type::Bool}});
  {
    Store store(tmp.file);
    auto tx = store.begin();
    for (unsigned i = 0; i < 1024; ++i)
      tx.put(
          Node(NodeID::named("pad." + std::to_string(i)), NodeKind::Environment, Object{}));
    tx.put(makeType(errorType, mark));
    tx.put(packetType("i64"));
    tx.put(declared(K, typeRef(packet), Object{{"ok", 42}}));
    tx.put(makeFunction(F, sig, Array{"unwrap", readK}));
    tx.put(makeFunction(G, sig, Array{"call", F.str()}));
    tx.put(makeFunction(U, sig, 7));
    tx.put(makeTest(T, G, {}, 42, Object{}, TestSuite::Integration));
    tx.put(makeContract(C, F, true, Array{"eq", result, 42}));
    tx.put(Module{{{"entry", Export{G, sig}}}}.node(M));
    Engine cold(store, tx.commit());
    registerVerification(cold, Target::native(), runner);
    ASSERT_EQ(artifacts(cold).size(), 3u);
    ASSERT_TRUE(verify(cold).ok());
  }
  Store store(tmp.file);
  const auto base = store.head();
  auto tx = store.begin();
  tx.put(makeType(errorType, expanded));
  auto candidate = tx.preview();
  auto old = base.resolved(), changed = candidate.resolved();
  for (auto id : {packet, K, F, G}) {
    EXPECT_EQ(base.at(id).revision, candidate.at(id).revision);
    EXPECT_NE(old.at(id), changed.at(id));
  }
  EXPECT_EQ(old.at(U), changed.at(U));
  EXPECT_EQ(candidate.at(F).dependencies,
            (std::vector<Dependency>{{K, DependencyKind::Resource}}));
  EXPECT_EQ(readConstant(candidate, K).type, Type::result(Type::I64, expanded));
  auto subset = moduleSnapshot(candidate, M);
  for (auto id : {packet, errorType, K, F, G, M, T, C})
    EXPECT_TRUE(subset.find(id));
  EXPECT_EQ(subset.size(), 8u);
  Engine cached(store, candidate), fresh(store, candidate, CacheMode::Disabled);
  for (auto *engine : {&cached, &fresh})
    registerVerification(*engine, Target::native(), runner);
  auto compiled = artifacts(cached);
  EXPECT_EQ(compiled, artifacts(fresh));
  auto report = verify(cached, Policy::Default, 3);
  EXPECT_TRUE(report.ok());
  EXPECT_EQ(evidence(report), evidence(verify(fresh)));
  EXPECT_EQ(cached.events("objects_carried"), 2u);
  EXPECT_EQ(cached.events("type_checks_carried"), 2u);
  EXPECT_EQ(cached.stats("constant_value").executions, 1u);
  EXPECT_EQ(cached.stats("type_check").executedNodes, std::vector<NodeID>{F});
  EXPECT_EQ(cached.run("type_check", F).output, fresh.run("type_check", F).output);
  EXPECT_EQ(runner.execute(cached, G, {}), 42);
  Engine next(store, tx.commit());
  registerVerification(next, Target::native(), runner);
  EXPECT_EQ(artifacts(next), compiled);
  EXPECT_TRUE(verify(next).ok());
  EXPECT_EQ(statistics(next).at("query_executions"), 0);
}

void invalidate(bool paged) {
  TemporaryStore tmp;
  Objects before;
  {
    Store store(tmp.file);
    Engine cold(store, seed(store, paged));
    registerVerification(cold, Target::native(), runner);
    before = artifacts(cold);
    ASSERT_EQ(before.size(), 4u);
    ASSERT_TRUE(verify(cold).ok());
  }
  Store store(tmp.file);
  const auto base = store.head();
  auto tx = store.begin();
  tx.put(makeConstant(K, Type::I64, 22));
  auto candidate = tx.preview();
  EXPECT_THROW(authorize(base, candidate, Access::Implementation), Error);
  EXPECT_EQ(base.group(NodeKind::Function).digest,
            candidate.group(NodeKind::Function).digest);
  EXPECT_NE(base.at(K).fingerprint(DependencyKind::Resource),
            candidate.at(K).fingerprint(DependencyKind::Resource));
  auto old = base.resolved(), changed = candidate.resolved();
  for (auto id : {F, G, H})
    EXPECT_NE(old.at(id), changed.at(id));
  EXPECT_EQ(old.at(U), changed.at(U));
  Engine after(store, candidate);
  registerVerification(after, Target::native(), runner);
  auto objects = artifacts(after);
  auto failed = verify(after);
  EXPECT_FALSE(failed.ok());
  EXPECT_EQ(after.events("objects_carried"), paged ? 2u : 0u);
  EXPECT_EQ(after.events("type_checks_carried"), paged ? 2u : 0u);
  for (auto id : {F, G})
    EXPECT_NE(before.at(id), objects.at(id));
  for (auto id : {H, U})
    EXPECT_EQ(before.at(id), objects.at(id));
  EXPECT_EQ(after.stats("compile").executions, 2u);
  EXPECT_EQ(after.stats("type_check").executions, 2u);
  EXPECT_EQ(after.stats("run_test").executions, 2u);
  EXPECT_EQ(after.events("solver_check"), 1u);
  EXPECT_EQ(runner.execute(after, H, {}), 44);
  Engine oracle(store, candidate, CacheMode::Disabled);
  registerVerification(oracle, Target::native(), runner);
  EXPECT_EQ(artifacts(oracle), objects);
  auto fresh = verify(oracle);
  EXPECT_EQ(fresh.diagnostics, failed.diagnostics);
  EXPECT_EQ(evidence(fresh), evidence(failed));
  Engine again(store, tx.commit());
  registerVerification(again, Target::native(), runner);
  EXPECT_EQ(artifacts(again), objects);
  EXPECT_EQ(evidence(verify(again)), evidence(failed));
  EXPECT_EQ(again.stats("compile").executions, 0u);
  EXPECT_EQ(again.stats("run_test").executions, 0u);

  auto undo = store.begin();
  EXPECT_THROW(undo.put(Node(K, NodeKind::Type, Object{})), Error);
  for (auto &bad :
       {makeConstant(K, Type::Bool, true), Node(K, NodeKind::Constant, Object{})}) {
    undo.put(bad);
    Engine invalid(store, undo.preview());
    registerVerification(invalid, Target::native(), runner);
    EXPECT_THROW(artifacts(invalid), Error);
    auto report = verify(invalid);
    EXPECT_FALSE(report.ok());
    // Two unaffected functions always pass. A well-formed Boolean declaration
    // is also valid on its own even though the arithmetic readers reject it.
    EXPECT_EQ(report.checked, Constant::accepts(bad) ? 3u : 2u);
    Engine clean(store, undo.preview(), CacheMode::Disabled);
    registerVerification(clean, Target::native(), runner);
    EXPECT_EQ(report.diagnostics, verify(clean).diagnostics);
  }
  undo.put(makeConstant(K, Type::I64, 21, Object{{"name", "restored"}}));
  undo.put(makeConstant(NodeID::named("unused"), Type::I64, 1));
  Engine restored(store, undo.commit());
  registerVerification(restored, Target::native(), runner);
  EXPECT_EQ(artifacts(restored), before);
  EXPECT_TRUE(verify(restored).ok());
  EXPECT_EQ(restored.stats("type_check").executions, 0u);
  EXPECT_EQ(restored.stats("compile").executions, 0u);
  EXPECT_EQ(restored.stats("run_test").executions, 0u);
  EXPECT_EQ(restored.events("solver_check"), 0u);
  EXPECT_EQ(runner.execute(restored, H, {}), 42);
}

TEST(Constants, DirectReadersInvalidateAndUnusedEditsReuseBothObjectsAndEvidence) {
  invalidate(false);
}
TEST(Constants, LargeGraphSummariesAccountForValuesTypesAndKinds) { invalidate(true); }
} // namespace
} // namespace graphc::test
