#include "../TestStore.h"
#include "graphc/Cache/Exchange.h"
#include "graphc/Lowering/Compiler.h"
#include <gtest/gtest.h>
#include <sqlite3.h>

namespace graphc::test {
namespace {

const NodeID leaf = NodeID::named("leaf"), parent = NodeID::named("parent"),
             extra = NodeID::named("extra");
const Value x = Array{"arg", 0};
const Signature unary{{Type::I64}, Type::I64};

Snapshot seed(Store &store, int count) {
  auto tx = store.begin();
  for (int i = 0; i < count; ++i) {
    auto id = NodeID::named(std::to_string(i));
    if (count > 1024)
      tx.put(makeFunction(id, unary, i));
    else
      tx.put(Node(id, NodeKind::Constant, Object{{"value", i}}));
  }
  tx.put(makeFunction(leaf, unary, x));
  tx.put(makeFunction(parent, unary, Array{"call", leaf.str(), x}));
  return tx.commit();
}

using Catalog = std::map<NodeID, std::pair<Digest, uint64_t>>;
Catalog build(Engine &engine, UnitOutput output, unsigned optimization = 0,
              std::optional<NodeID> root = {}) {
  registerCompiler(engine, Target::native(optimization));
  Catalog result;
  for (auto &unit : compileUnits(engine, root, 4, output)) {
    if (output == UnitOutput::Object) {
      EXPECT_EQ(hash("blob", unit.object), unit.digest);
      EXPECT_EQ(unit.object.size(), unit.size);
    } else {
      EXPECT_TRUE(unit.object.empty());
    }
    EXPECT_GT(unit.size, 0u);
    EXPECT_TRUE(result.empty() || result.rbegin()->first < unit.id);
    result.emplace(unit.id, std::pair{unit.digest, unit.size});
  }
  return result;
}

TEST(Catalog, MultiplePagesSparseUpdatesAndReopenedMaterializationMatchFreshBytes) {
  TemporaryStore tmp;
  Catalog initial;
  {
    Store store(tmp.file);
    Engine cold(store, seed(store, 1026));
    initial = build(cold, UnitOutput::DigestOnly);
    EXPECT_EQ(initial.size(), 1028u);
    EXPECT_EQ(cold.stats("compile").executions, initial.size());
  }
  Store store(tmp.file);
  Engine warm(store, store.head());
  EXPECT_EQ(build(warm, UnitOutput::Object), initial);
  EXPECT_EQ(warm.events("objects_carried"), initial.size());
  EXPECT_EQ(warm.stats("compile").validations, 0u);
  auto edit = store.begin();
  edit.put(makeFunction(leaf, unary, Array{"sub", x, 1}));
  edit.put(makeFunction(extra, unary, Array{"mul", x, 2}));
  edit.erase(NodeID::named("65"));
  auto written = edit.commit();
  Engine changed(store, written);
  auto latest = build(changed, UnitOutput::DigestOnly);
  EXPECT_EQ(changed.events("objects_carried"), initial.size() - 2);
  EXPECT_EQ(changed.stats("compile").executions, 2u);
  EXPECT_NE(latest.at(leaf), initial.at(leaf));
  EXPECT_EQ(latest.at(parent), initial.at(parent));
  EXPECT_EQ(latest.size(), initial.size());
  Engine independent(store, store.head(), CacheMode::Disabled);
  EXPECT_EQ(build(independent, UnitOutput::Object), latest);
  EXPECT_EQ(independent.stats("compile").executions, latest.size());
  EXPECT_EQ(independent.events("objects_carried"), 0u);
  Engine signing(store, store.head(), CacheMode::LookupOnly);
  EXPECT_EQ(build(signing, UnitOutput::DigestOnly), latest);
  EXPECT_EQ(signing.events("objects_carried"), 0u);
  EXPECT_EQ(signing.stats("compile").reused, latest.size());
}

TEST(Catalog, TargetIdentityRootsMetadataAndInvalidSignaturesStaySeparate) {
  TemporaryStore tmp;
  Store store(tmp.file);
  Engine cold(store, seed(store, 1024));
  auto initial = build(cold, UnitOutput::Object);
  auto tx = store.begin();
  tx.put(makeFunction(leaf, unary, x, Object{{"name", "renamed"}}));
  Engine rename(store, tx.commit());
  EXPECT_EQ(build(rename, UnitOutput::DigestOnly), initial);
  EXPECT_EQ(rename.events("objects_carried"), 2u);
  Engine optimized(store, store.head());
  auto other = build(optimized, UnitOutput::Object, 2);
  EXPECT_EQ(optimized.stats("compile").executions, 2u);
  EXPECT_EQ(optimized.events("objects_carried"), 0u);
  Engine again(store, store.head());
  EXPECT_EQ(build(again, UnitOutput::DigestOnly, 2), other);
  EXPECT_EQ(again.events("objects_carried"), 2u);
  Engine root(store, store.head());
  auto selected = build(root, UnitOutput::Object, 0, leaf);
  EXPECT_EQ(selected.size(), 1u);
  EXPECT_EQ(selected.at(leaf), initial.at(leaf));

  auto invalid = store.begin();
  invalid.put(makeFunction(leaf, {{Type::Bool}, Type::I64}, 0));
  Engine broken(store, invalid.preview());
  EXPECT_THROW(build(broken, UnitOutput::DigestOnly), Error);
  invalid.put(makeFunction(parent, unary, Array{"call", leaf.str(), true}));
  Engine fixed(store, invalid.preview());
  auto repaired = build(fixed, UnitOutput::Object);
  Engine oracle(store, invalid.preview(), CacheMode::Disabled);
  EXPECT_EQ(build(oracle, UnitOutput::Object), repaired);

  CacheExchange::clear(store);
  Engine empty(store, store.head());
  EXPECT_EQ(build(empty, UnitOutput::DigestOnly), initial);
  EXPECT_EQ(empty.stats("compile").executions, 2u);
}

TEST(Catalog, NativeWrappersPropagateOnlyThroughInlinedCallEdges) {
  TemporaryStore tmp;
  Store store(tmp.file);
  (void)seed(store, 1024);
  Signature sig{{Type::I64}, Type::I64, {}, {{"log.entry", {{Type::I64}, Type::I64}}}};
  auto top = NodeID::named("top"), offset = NodeID::named("offset");
  auto wrapper = [&](NodeID id, const Value &arg, bool expand = true) {
    auto payload = sig.description();
    if (expand)
      payload["inline"] = true;
    payload["body"] = Array{"external", "log.entry", arg};
    return functionNode(id, std::move(payload));
  };
  auto argument = Array{"add", x, Array{"const", offset.str()}};
  auto tx = store.begin();
  tx.put(makeConstant(offset, Type::I64, 1));
  tx.put(wrapper(leaf, argument));
  tx.put(wrapper(parent, Array{"call", leaf.str(), x}));
  tx.put(makeFunction(extra, sig, Array{"call", parent.str(), x}));
  tx.put(makeFunction(top, sig, Array{"call", extra.str(), x}));
  Engine first(store, tx.commit());
  auto initial = build(first, UnitOutput::Object);
  auto ir = first.run("llvm_ir", extra).bytes;
  EXPECT_EQ(ir.find(symbol(leaf)), std::string::npos);
  EXPECT_EQ(ir.find(symbol(parent)), std::string::npos);
  EXPECT_NE(ir.find("graphc_external"), std::string::npos);
  EXPECT_NE(first.run("llvm_ir", top).bytes.find(symbol(extra)), std::string::npos);

  auto check = [&](Node replacement, size_t carried) {
    auto change = store.begin();
    change.put(std::move(replacement));
    auto snapshot = change.commit();
    Engine warm(store, snapshot);
    auto result = build(warm, UnitOutput::Object);
    EXPECT_EQ(warm.events("objects_carried"), carried);
    EXPECT_EQ(result.at(top), initial.at(top));
    Engine fresh(store, snapshot, CacheMode::Disabled);
    EXPECT_EQ(build(fresh, UnitOutput::Object), result);
    EXPECT_EQ(fresh.events("objects_carried"), 0u);
    EXPECT_EQ(decode(warm.run("reproduce", extra).bytes).at("status"), Value("passed"));
    return result;
  };
  auto updated = check(makeConstant(offset, Type::I64, 7), 1);
  for (auto id : {leaf, parent, extra})
    EXPECT_NE(initial.at(id), updated.at(id));
  auto separate = check(wrapper(leaf, argument, false), 1);
  EXPECT_NE(separate.at(parent), updated.at(parent));
  EXPECT_NE(separate.at(extra), updated.at(extra));
  auto unchanged = check(makeConstant(offset, Type::I64, 8), 3);
  EXPECT_NE(unchanged.at(leaf), separate.at(leaf));
  EXPECT_EQ(unchanged.at(extra), separate.at(extra));
  auto expanded = check(wrapper(leaf, argument), 1);
  EXPECT_NE(expanded.at(extra), unchanged.at(extra));

  auto cycle = store.begin();
  cycle.put(wrapper(leaf, Array{"call", parent.str(), x}));
  Engine bad(store, cycle.preview());
  EXPECT_THROW(build(bad, UnitOutput::Object), Error);
}

TEST(Catalog, FailureAnnotationInvalidatesADiscardingCallerInWarmAndFreshBuilds) {
  TemporaryStore tmp;
  Store store(tmp.file);
  (void)seed(store, 1024);
  Signature status{{Type::I64}, Type::Bool};
  const Value produces = Array{"ge", x, 0};
  const Value call = Array{"call", leaf.str(), x};
  auto tx = store.begin();
  tx.put(makeFunction(leaf, status, produces));
  tx.put(makeFunction(parent, unary, Array{"let", call, 0}));
  Engine first(store, tx.commit());
  ASSERT_EQ(build(first, UnitOutput::Object).size(), 2u);

  auto edit = store.begin();
  status.failure = "false";
  edit.put(makeFunction(leaf, status, produces));
  auto changed = edit.commit();
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, changed, mode);
    try {
      (void)build(engine, UnitOutput::Object);
      FAIL() << "unchecked caller survived annotation change";
    } catch (const Error &error) {
      EXPECT_EQ(error.code, "unchecked_result");
      EXPECT_EQ(error.node, parent.str());
      ASSERT_TRUE(error.location);
    }
  }

  auto repair = store.begin();
  repair.put(makeFunction(parent, unary, Array{"if", call, 0, -1}));
  auto latest = repair.commit();
  Engine warm(store, latest), fresh(store, latest, CacheMode::Disabled);
  EXPECT_EQ(build(warm, UnitOutput::Object), build(fresh, UnitOutput::Object));
}

TEST(Catalog, ObjectBytesCheckedWhenFetchedAndCorruptedDirectoryRejected) {
  TemporaryStore tmp;
  Store store(tmp.file);
  Engine cold(store, seed(store, 1024));
  auto initial = build(cold, UnitOutput::Object);
  auto corrupt = [&](std::string statement) {
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, statement.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_changes(db), 1);
    sqlite3_close(db);
  };
  corrupt("UPDATE blobs SET data=X'00' WHERE hash='" + initial.at(parent).first.hex() + "'");
  Engine summary(store, store.head());
  EXPECT_EQ(build(summary, UnitOutput::DigestOnly), initial);
  Engine materialize(store, store.head());
  EXPECT_THROW(build(materialize, UnitOutput::Object), Error);
  corrupt("UPDATE result_index SET data=X'00'");
  Engine indexed(store, store.head());
  EXPECT_THROW(build(indexed, UnitOutput::DigestOnly), Error);
  Engine clean(store, store.head(), CacheMode::Disabled);
  EXPECT_EQ(build(clean, UnitOutput::Object), initial);
}

} // namespace
} // namespace graphc::test
