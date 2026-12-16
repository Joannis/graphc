#include "graphc/API/JSON.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const auto R = NodeID::named("fixture"), F = NodeID::named("size"), T = NodeID::named("case");
const Runner runner{GRAPHC_RUNNER};
const Signature reader{{}, Type::I64, {true, false}};

FixtureRef stage(Transaction &tx, const std::string &bytes) {
  auto nodes = makeFixture(R, Input(bytes));
  for (const auto &node : nodes)
    tx.put(node);
  return FixtureRef::fromRoot(nodes.front());
}

Node test(FixtureRef ref, int64_t expected) {
  return testNode(T, Object{{"subject", F.str()},
                            {"args", Array{}},
                            {"input", ref.value()},
                            {"expected", expected}});
}

TEST(Fixtures, OrderLengthAndPayloadAreCanonicalAcrossLogicalIdentities) {
  auto content = std::string(FixtureChunkBytes, 'a') + std::string("\x00\xff", 2);
  Input input(content);
  auto a = makeFixture(R, input), b = makeFixture(NodeID::named("other"), input);
  auto empty = makeFixture(NodeID::named("empty"), Input(""));
  ASSERT_EQ(a.size(), 3u);
  ASSERT_EQ(b.size(), a.size());
  EXPECT_NE(a[0].revision, b[0].revision);
  for (size_t i = 1; i < a.size(); ++i) {
    EXPECT_NE(a[i].id, b[i].id);
    EXPECT_EQ(a[i].revision, b[i].revision);
    EXPECT_TRUE(a[i].dependencies.empty());
  }
  EXPECT_EQ(a[2].payload.at("resources").at("hex").string(), "00ff");
  EXPECT_EQ(fixtureParts(a[0]), (std::vector{a[1].id, a[2].id}));
  EXPECT_TRUE(fixtureParts(empty[0]).empty());
  EXPECT_TRUE(isFixture(a[0]));
  EXPECT_FALSE(isFixture(a[1]));
  auto ref = FixtureRef::fromRoot(a[0]);
  EXPECT_EQ(ref.digest.hex(), input.identity().at("digest").string());
  EXPECT_EQ(FixtureRef::parse(ref.value()), ref);
  EXPECT_EQ(FixtureRef::fromRoot(b[0]).digest, ref.digest);
  EXPECT_EQ(makeFixture(R, input, Object{{"name", "new"}})[0].revision, a[0].revision);

  Store store(":memory:");
  auto tx = store.begin();
  for (const auto &node : a)
    tx.put(node);
  tx.put(empty[0]);
  auto snapshot = tx.commit();
  for (auto mode : {CacheMode::Persistent, CacheMode::LookupOnly, CacheMode::Disabled}) {
    Engine engine(store, snapshot, mode);
    registerFixtures(engine);
    EXPECT_EQ(ref.read(engine), content);
    EXPECT_TRUE(FixtureRef::fromRoot(empty.front()).read(engine).empty());
    EXPECT_EQ(engine.stats("fixture").executions, mode == CacheMode::LookupOnly ? 0u : 2u);
  }
  auto next = makeFixture(R, Input(std::string(FixtureChunkBytes, 'a') + "XY"));
  EXPECT_EQ(next[1].id, a[1].id);
  EXPECT_EQ(next[1].revision, a[1].revision);
  EXPECT_EQ(next[2].id, a[2].id);
  EXPECT_NE(next[2].revision, a[2].revision);
}

TEST(Fixtures, MalformedEdgesOrBytesNeverProduceAPass) {
  Store store(":memory:");
  auto tx = store.begin();
  auto ref = stage(tx, "a");
  tx.put(makeFunction(F, reader, Array{"input_length"}));
  tx.put(test(ref, 1));
  auto snapshot = tx.commit();
  Engine first(store, snapshot);
  registerVerification(first, Target::native(), runner);
  ASSERT_TRUE(verify(first).ok());
  const auto &root = snapshot.at(R);
  const auto &part = snapshot.at(fixtureParts(root).front());
  auto reject = [&](Node node) {
    auto edit = store.begin();
    edit.put(std::move(node));
    auto modified = edit.preview();
    EXPECT_THROW(authorize(snapshot, modified, Access::Implementation), Error);
    for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
      Engine engine(store, modified, mode);
      registerVerification(engine, Target::native(), runner);
      auto report = verify(engine);
      EXPECT_FALSE(report.ok());
      EXPECT_FALSE(report.diagnostics.empty());
      EXPECT_EQ(engine.events("test_execution"), 0u);
      EXPECT_EQ(engine.events("jit_link"), 0u);
    }
  };
  reject(Node(R, root.kind, root.payload));
  reject(Node(R, root.kind, root.payload, {{part.id, DependencyKind::Implementation}}));
  EXPECT_THROW(store.begin().put(Node(part.id, NodeKind::External, part.payload)), Error);
  // A new store could receive these as initial bindings without a prior kind.
  Store other(":memory:");
  auto forged = other.begin();
  forged.put(root);
  forged.put(Node(part.id, NodeKind::External, part.payload));
  Engine invalidKind(other, forged.preview());
  registerFixtures(invalidKind);
  EXPECT_THROW(ref.read(invalidKind), Error);
  reject(Node(part.id, part.kind, part.payload, {{F, DependencyKind::Resource}}));
  reject(
      Node(T, NodeKind::Test, snapshot.at(T).payload, {{F, DependencyKind::Implementation}}));
  for (auto hex : {"", "6A", "ff", "0g", "6162"}) {
    auto altered = part.payload.object();
    altered["resources"] = Object{{"hex", hex}};
    reject(Node(part.id, part.kind, std::move(altered)));
  }
  for (auto &value :
       Array{Object{{"fixture", R.str()}}, Object{{"fixture", R.str()}, {"digest", "bad"}},
             Object{{"fixture", R.str()}, {"digest", ref.digest.hex()}, {"hex", "61"}}})
    EXPECT_THROW(FixtureRef::parse(value), Error);
  Engine original(store, snapshot);
  registerVerification(original, Target::native(), runner);
  EXPECT_TRUE(verify(original).ok());
  EXPECT_EQ(original.stats("fixture").executions, 0u);
  EXPECT_EQ(original.stats("run_test").executions, 0u);
}

TEST(Fixtures, ChangedBytesRequireANewTestPinEvenWhenTheResultIsIdentical) {
  Store store(":memory:");
  auto tx = store.begin();
  auto ref = stage(tx, "old");
  auto before = test(ref, 3);
  tx.put(makeFunction(F, reader, Array{"input_length"}));
  tx.put(before);
  Engine initial(store, tx.commit());
  registerVerification(initial, Target::native(), runner);
  auto cold = verify(initial);
  ASSERT_TRUE(cold.ok());
  auto draft = store.begin();
  auto changed = stage(draft, "new");
  Engine mismatch(store, draft.preview());
  registerVerification(mismatch, Target::native(), runner);
  auto blocked = verify(mismatch);
  ASSERT_FALSE(blocked.ok());
  ASSERT_EQ(blocked.diagnostics.size(), 1u);
  EXPECT_EQ(blocked.diagnostics[0].at("error").string(), "fixture_digest");
  EXPECT_EQ(mismatch.events("test_execution"), 0u);
  auto edited = test(changed, 3);
  EXPECT_NE(before.revision, edited.revision);
  draft.put(edited);
  Engine update(store, draft.commit());
  registerVerification(update, Target::native(), runner);
  auto report = verify(update);
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(update.stats("compile").executions, 0u);
  EXPECT_EQ(update.stats("fixture").executions, 0u);
  EXPECT_EQ(update.events("test_execution"), 1u);
  EXPECT_NE(cold.evidence.at(0).key, report.evidence.at(0).key);
}

TEST(Fixtures, RepeatedRootStillChecksTheExpectedOutputPin) {
  Store store(":memory:");
  auto tx = store.begin();
  auto ref = stage(tx, "x");
  tx.put(makeFunction(F, Signature{{}, Type::I64, {true, true}},
                      Array{"emit", Array{"byte", 0}}));
  auto observe = [&](FixtureRef output) {
    return testNode(T, Object{{"subject", F.str()},
                              {"args", Array{}},
                              {"expected", 120},
                              {"input", ref.value()},
                              {"expected_output", output.value()}});
  };
  tx.put(observe(ref));
  Engine first(store, tx.commit());
  registerVerification(first, Target::native(), runner);
  ASSERT_TRUE(verify(first).ok());

  auto draft = store.begin();
  draft.put(observe({ref.id, hash("input-bytes", "y")}));
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, draft.preview(), mode);
    registerVerification(engine, Target::native(), runner);
    auto report = verify(engine);
    ASSERT_FALSE(report.ok());
    ASSERT_EQ(report.diagnostics.size(), 1u);
    EXPECT_EQ(report.diagnostics.front().at("error").string(), "fixture_digest");
    EXPECT_EQ(engine.events("test_execution"), 0u);
  }
}

TEST(Fixtures, ParallelTestsShareOneResourceAndRecordBothRoles) {
  Store store(":memory:");
  auto tx = store.begin();
  auto ref = stage(tx, "x");
  tx.put(makeFunction(F, Signature{{}, Type::I64, {true, true}},
                      Array{"emit", Array{"byte", 0}}));
  for (int i = 0; i < 8; ++i) {
    auto node = testNode(NodeID::named("case." + std::to_string(i)),
                         Object{{"subject", F.str()},
                                {"args", Array{}},
                                {"expected", 120},
                                {"input", ref.value()},
                                {"expected_output", ref.value()}});
    EXPECT_EQ(node.dependencies.size(), 2u);
    tx.put(std::move(node));
  }
  auto snapshot = tx.commit();
  Engine cold(store, snapshot);
  registerVerification(cold, Target::native(), runner);
  auto report = verify(cold, Policy::Tested, 4);
  ASSERT_TRUE(report.ok()) << json(report.value(cold));
  EXPECT_EQ(cold.stats("fixture").executions, 1u);
  EXPECT_EQ(cold.events("test_execution"), 8u);
  EXPECT_EQ(cold.stats("compile").executions, 1u);
  auto &details = report.evidence[0].details;
  EXPECT_NE(details.at("input").at("digest"), details.at("expected_output").at("digest"));
  Engine warm(store, snapshot);
  registerVerification(warm, Target::native(), runner);
  EXPECT_TRUE(verify(warm, Policy::Tested, 4).ok());
  EXPECT_EQ(warm.stats("fixture").blobReads, 0u);
  EXPECT_EQ(warm.events("test_execution"), 0u);
}
} // namespace
} // namespace graphc::test
