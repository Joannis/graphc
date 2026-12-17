#include "../../lib/Semantics/Functions.h"
#include "../../lib/Verification/Assertions.h"
#include "../TestStore.h"
#include "graphc/Cache/Exchange.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>
#include <sqlite3.h>

namespace graphc::test {
namespace {

const NodeID source = NodeID::named("source"), caller = NodeID::named("caller"),
             test = NodeID::named("unit"), other = NodeID::named("other");
const Value input = Array{"arg", 0};
const Signature unary{{Type::I64}, Type::I64};

Snapshot seed(Store &store) {
  auto tx = store.begin();
  for (int i = 0; i < 1040; ++i)
    tx.put(makeFunction(NodeID::named(std::to_string(i)), unary, i));
  tx.put(makeFunction(source, unary, input));
  tx.put(makeFunction(caller, unary, Array{"call", source.str(), input}));
  tx.put(makeTest(test, caller, {1}, 1));
  return tx.commit();
}

Report check(Engine &engine, Policy policy = Policy::Default) {
  registerVerification(engine, Target::native(), Runner{GRAPHC_RUNNER});
  return verify(engine, policy, 3);
}

TEST(FunctionPlan, AnUnchangedSetCarriesTypesButAlwaysChecksObligations) {
  TemporaryStore tmp;
  {
    Store store(tmp.file);
    auto initial = seed(store);
    auto grouped = initial.group(NodeKind::Function);
    EXPECT_EQ(store.head().group(NodeKind::Function).digest, grouped.digest);
    EXPECT_EQ(grouped.count, 1042u);
    Engine cold(store, initial);
    EXPECT_TRUE(check(cold).ok());
    EXPECT_EQ(cold.stats("type_check").executions, grouped.count);
  }
  Store store(tmp.file);
  Engine warm(store, store.head());
  EXPECT_TRUE(check(warm).ok());
  EXPECT_EQ(warm.events("type_checks_carried"), 1042u);
  EXPECT_EQ(warm.stats("type_check").executions, 0u);
  EXPECT_LE(warm.stats("type_check").validations, 2u);
  EXPECT_EQ(warm.stats("run_test").reused, 1u);
  auto edit = store.begin();
  edit.put(makeTest(test, caller, {1}, 42));
  Engine changed(store, edit.preview());
  auto failed = check(changed);
  EXPECT_FALSE(failed.ok());
  EXPECT_EQ(changed.events("type_checks_carried"), 1042u);
  EXPECT_EQ(changed.stats("compile").executions, 0u);
  EXPECT_EQ(changed.stats("run_test").executions, 1u);
  Engine fresh(store, edit.preview(), CacheMode::Disabled);
  auto oracle = check(fresh);
  EXPECT_FALSE(oracle.ok());
  EXPECT_GE(fresh.stats("type_check").executions, 1042u);
  EXPECT_EQ(fresh.events("type_checks_carried"), 0u);
  ASSERT_EQ(failed.evidence.size(), 1u);
  ASSERT_EQ(oracle.evidence.size(), 1u);
  EXPECT_EQ(failed.evidence.front().value(), oracle.evidence.front().value());

  for (auto policy : {Policy::Tested, Policy::Critical, Policy::Release}) {
    Engine stronger(store, store.head());
    auto report = check(stronger, policy);
    EXPECT_FALSE(report.ok());
    EXPECT_EQ(report.checked, 1042u);
    EXPECT_EQ(stronger.events("type_checks_carried"), 1042u);
    EXPECT_EQ(report.diagnostics.size(), policy == Policy::Tested     ? 1041u
                                         : policy == Policy::Critical ? 1042u
                                                                      : 1u);
  }
  Engine signing(store, store.head(), CacheMode::LookupOnly);
  EXPECT_TRUE(check(signing).ok());
  EXPECT_EQ(signing.events("type_checks_carried"), 0u);
  EXPECT_EQ(signing.stats("type_check").reused, 1042u);
  EXPECT_GT(CacheExchange::clear(store), 1042);
  Engine cleared(store, store.head());
  EXPECT_TRUE(check(cleared).ok());
  EXPECT_EQ(cleared.events("type_checks_carried"), 0u);
  EXPECT_EQ(cleared.stats("type_check").executions, 1042u);
}

TEST(FunctionPlan, CallersDependOnSignatureAndEffectsButNotAnUnchangedBody) {
  TemporaryStore tmp;
  Store store(tmp.file);
  Engine initial(store, seed(store));
  ASSERT_TRUE(check(initial).ok());
  auto tx = store.begin();
  tx.put(makeFunction(source, unary, Array{"add", input, 0}));
  Engine changed(store, tx.preview());
  ASSERT_TRUE(check(changed).ok());
  EXPECT_EQ(changed.events("type_checks_carried"), 1041u);
  EXPECT_EQ(changed.stats("type_check").executedNodes, std::vector{source});
  auto second = tx.commit();
  EXPECT_EQ(store.predecessor(second)->digest(), initial.view().digest());
  store.branch("before", second.id());

  auto changeSignature = store.begin();
  changeSignature.put(makeFunction(source, {{Type::Bool}, Type::I64}, 1));
  for (int attempt = 0; attempt < 2; ++attempt) {
    Engine mismatch(store, changeSignature.preview());
    auto report = check(mismatch);
    EXPECT_FALSE(report.ok());
    EXPECT_EQ(report.checked, 1041u);
    EXPECT_EQ(mismatch.events("type_checks_carried"), 1040u);
    EXPECT_EQ(report.diagnostics.at(0).at("node").string(), caller.str());
    Engine fresh(store, changeSignature.preview(), CacheMode::Disabled);
    auto freshReport = check(fresh);
    EXPECT_EQ(report.diagnostics, freshReport.diagnostics);
    EXPECT_EQ(report.checked, freshReport.checked);
  }
  changeSignature.put(makeFunction(caller, unary, Array{"call", source.str(), true}));
  Engine fixed(store, changeSignature.commit());
  ASSERT_TRUE(check(fixed).ok());
  EXPECT_EQ(fixed.events("type_checks_carried"), 1040u);
  auto effect = store.begin("before");
  effect.put(functionNode(
      source,
      Object{{"interface", unary.value()}, {"body", input}, {"effects", Array{"io"}}}));
  Engine impure(store, effect.preview());
  EXPECT_FALSE(check(impure).ok());
  EXPECT_EQ(impure.events("type_checks_carried"), 1040u);

  auto remove = store.begin("before");
  remove.erase(source);
  remove.erase(caller);
  remove.erase(test);
  remove.put(makeFunction(other, unary, input));
  Engine reduced(store, remove.commit());
  auto reducedReport = check(reduced);
  EXPECT_TRUE(reducedReport.ok());
  EXPECT_EQ(reducedReport.checked, 1041u);
  EXPECT_EQ(reduced.events("type_checks_carried"), 1040u);
  EXPECT_EQ(reduced.stats("type_check").executedNodes, std::vector{other});
}

TEST(FunctionPlan, IndexedAssertionCandidatesFollowDraftsRevertsRemovalsAndRestarts) {
  TemporaryStore tmp;
  auto guard = Array{"assert", Array{"gt", Array{"call", source.str(), input}, 0}, input};
  auto checkEdits = [&](Store &store, const Snapshot &snapshot, bool affected) {
    auto tx = store.begin();
    tx.put(makeFunction(source, unary, 0));
    auto draft = tx.preview();
    auto ids = draft.changesFrom(snapshot);
    std::set<NodeID> expected;
    if (affected)
      expected.insert(source);
    EXPECT_EQ(detail::assertionEdits(snapshot, draft, ids, &store), expected);
    EXPECT_EQ(detail::assertionEdits(snapshot, draft, ids, nullptr), expected);
  };
  {
    Store store(tmp.file);
    auto plain = seed(store);
    Engine initial(store, plain);
    ASSERT_TRUE(check(initial).ok());
    auto plainSubjects = detail::CheckPlan::guardSubjects(store, plain);
    ASSERT_TRUE(plainSubjects);
    EXPECT_TRUE(plainSubjects->empty());
    checkEdits(store, plain, false);
    auto add = store.begin();
    add.put(makeFunction(caller, unary, guard));
    add.put(makeFunction(other, unary,
                         Array{"assert", true, Array{"call", source.str(), input}}));
    auto next = add.commit();
    // A previous snapshot's index must never suppress the fallback.
    EXPECT_FALSE(detail::CheckPlan::guardSubjects(store, next));
    checkEdits(store, next, true);
    Engine changed(store, next);
    ASSERT_TRUE(check(changed).ok());
    EXPECT_EQ(changed.stats("type_check").executions, 2u);
  }
  Store store(tmp.file);
  const auto current = store.head();
  auto subjects = detail::CheckPlan::guardSubjects(store, current);
  ASSERT_TRUE(subjects);
  EXPECT_EQ(*subjects, (std::set<NodeID>{caller, other}));
  checkEdits(store, current, true);
  auto remove = store.begin();
  remove.erase(caller);
  remove.erase(test);
  auto next = remove.commit();
  Engine reduced(store, next);
  EXPECT_TRUE(check(reduced).ok());
  subjects = detail::CheckPlan::guardSubjects(store, next);
  ASSERT_TRUE(subjects);
  EXPECT_EQ(*subjects, std::set<NodeID>{other});
  // The remaining call computes the return value only.
  checkEdits(store, next, false);
  auto restore = store.begin();
  restore.put(current.at(caller));
  restore.put(current.at(test));
  auto restored = restore.commit();
  EXPECT_EQ(restored.digest(), current.digest());
  checkEdits(store, restored, true);
  sqlite3 *db = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &db), SQLITE_OK);
  EXPECT_EQ(sqlite3_exec(db, "UPDATE result_index SET data=X'00'", nullptr, nullptr, nullptr),
            SQLITE_OK);
  sqlite3_close(db);
  EXPECT_THROW(detail::CheckPlan::guardSubjects(store, restored), Error);
  auto attack = store.begin();
  attack.put(makeFunction(source, unary, 0));
  EXPECT_THROW(
      detail::authorizeEdit(restored, attack.preview(), Access::Implementation, &store),
      Error);
  EXPECT_THROW(authorize(restored, attack.preview(), Access::Implementation), Error);
}

TEST(FunctionPlan, CustomQueriesAndCorruptedSummariesCannotStandInForBuiltinValidation) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto snapshot = seed(store);
  Engine cold(store, snapshot);
  ASSERT_TRUE(check(cold).ok());
  Engine alternate(store, store.head());
  alternate.define("type_check", "foreign", {},
                   [](Context &, NodeID, const Value &) -> std::string {
                     throw Error("type", "custom rejection");
                   });
  auto custom = verify(alternate);
  EXPECT_FALSE(custom.ok());
  EXPECT_EQ(custom.checked, 0u);
  EXPECT_EQ(alternate.events("type_checks_carried"), 0u);
  EXPECT_EQ(alternate.stats("type_check").executions, 1042u);
  sqlite3 *db = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &db), SQLITE_OK);
  EXPECT_EQ(sqlite3_exec(db, "UPDATE result_index SET data=X'00'", nullptr, nullptr, nullptr),
            SQLITE_OK);
  EXPECT_EQ(sqlite3_changes(db), 1);
  sqlite3_close(db);
  Engine corrupt(store, store.head());
  EXPECT_THROW((void)check(corrupt), Error);
  Engine fresh(store, store.head(), CacheMode::Disabled);
  EXPECT_TRUE(check(fresh).ok());
}
} // namespace
} // namespace graphc::test
