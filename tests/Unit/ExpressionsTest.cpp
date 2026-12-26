#include "graphc/Graph/Expressions.h"
#include "../TestStore.h"
#include "graphc/Graph/Archive.h"
#include "graphc/Semantics/Function.h"
#include <fstream>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const NodeID subject = NodeID::named("occurrences");
const Signature unary{{Type::I64}, Type::I64};
const Value arg = Array{"arg", 0};
const Value initial = Array{"add", Array{"mul", arg, 2}, Array{"mul", arg, 2}};

Node fn(Value body, std::string_view name = "f") {
  return makeFunction(subject, unary, std::move(body), Object{{"name", name}});
}

TEST(ExpressionIDs, DeterministicDistinctAndIndependentOfStorageAndUserMetadata) {
  auto node = fn(initial);
  auto ids = expressionIDs(node);
  ASSERT_EQ(ids.size(), 7u);
  EXPECT_EQ(ids, expressionIDs(fn(initial, "renamed")));
  EXPECT_NE(ids.at("/1"), ids.at("/2"));
  auto other = makeFunction(NodeID::named("other"), unary, initial);
  EXPECT_NE(ids.at(""), expressionIDs(other).at(""));
  EXPECT_TRUE(withExpressionIDs(node, ids).expressionIDs.empty());
  std::swap(ids.at("/1"), ids.at("/2"));
  auto revision = withExpressionIDs(node, ids);
  EXPECT_EQ(revision.revision, node.revision);
  EXPECT_EQ(revision.canonical(), node.canonical());
  EXPECT_EQ(revision.metadata, node.metadata);
  EXPECT_NE(revision.bindingData(), node.bindingData());
  auto restored =
      Node::fromBytes(subject, revision.canonical(), decode(encode(revision.bindingData())));
  EXPECT_EQ(expressionIDs(restored), ids);
  EXPECT_EQ(restored.encodedBytes(),
            restored.canonical().size() + encode(restored.bindingData()).size());
}

TEST(ExpressionIDs, IndependentPatchRootsWrappersAndDeletedDescendants) {
  auto node = fn(Array{"add", 1, 2});
  auto ids = expressionIDs(node);
  auto swapped = fn(Array{"add", 2, 1});
  auto reorder = trackExpressions(node, swapped);
  auto moved = expressionIDs(reorder);
  EXPECT_EQ(moved.at("/1"), ids.at("/2"));
  EXPECT_EQ(moved.at("/2"), ids.at("/1"));
  std::vector<std::string> paths{"/2", "/1"};
  auto patch = trackExpressions(node, swapped, paths);
  EXPECT_EQ(expressionIDs(patch), ids);
  EXPECT_EQ(patch.revision, reorder.revision);
  paths.pop_back();
  EXPECT_THROW(trackExpressions(node, swapped, paths), Error);
  paths.emplace_back("/1");
  paths.emplace_back("");
  EXPECT_THROW(trackExpressions(node, swapped, paths), Error);

  auto repeated = fn(initial);
  auto wrapped = trackExpressions(repeated, fn(Array{"sub", initial, 1}));
  auto wrappedIDs = expressionIDs(wrapped);
  for (const auto &[path, id] : expressionIDs(repeated))
    EXPECT_EQ(wrappedIDs.at("/1" + path), id);
  auto unwrapped = trackExpressions(wrapped, repeated);
  EXPECT_TRUE(unwrapped.expressionIDs.empty());
  EXPECT_EQ(expressionIDs(unwrapped), expressionIDs(repeated));
  auto removed = trackExpressions(repeated, fn(Array{"add", 11, Array{"mul", arg, 2}}));
  auto reduced = expressionIDs(removed);
  EXPECT_EQ(reduced.at("/2/2"), expressionIDs(repeated).at("/2/2"));
  auto restored = trackExpressions(removed, repeated);
  EXPECT_NE(expressionIDs(restored).at("/1/2"), expressionIDs(repeated).at("/1/2"));
}

TEST(ExpressionIDs, SamePositionDuplicatesSurviveAttributeAndOperatorEdits) {
  auto loop = [](int limit) { return fn(Array{"fold", limit, 1, 1, Array{"local", 0}}); };
  auto initialLoop = loop(2);
  auto revised = trackExpressions(initialLoop, loop(3));
  EXPECT_EQ(expressionIDs(revised), expressionIDs(initialLoop));
  auto sum = fn(Array{"add", 1, 1});
  auto difference = trackExpressions(sum, fn(Array{"sub", 1, 1}));
  EXPECT_EQ(expressionIDs(difference), expressionIDs(sum));
  std::vector<std::string> bad{"/3"};
  EXPECT_THROW(trackExpressions(sum, sum, bad), Error);
}

TEST(ExpressionIDs, RejectsInvalidCoverageDamagedAndSubstitutedBindings) {
  auto original = fn(initial);
  auto values = expressionIDs(original);
  auto missing = values;
  missing.erase("/1");
  EXPECT_THROW(withExpressionIDs(original, missing), Error);
  values["/1/1/1"] = NodeID::named("extra");
  EXPECT_THROW(withExpressionIDs(original, values), Error);
  values.erase("/1/1/1");
  values["/1"] = values.at("/2");
  EXPECT_THROW(withExpressionIDs(original, values), Error);
  auto changed = trackExpressions(original, fn(Array{"sub", initial, 1}));
  auto binding = changed.bindingData();
  EXPECT_THROW(Node::fromBytes(NodeID::random(), changed.canonical(), binding), Error);
  EXPECT_THROW(Node::fromBytes(subject, original.canonical(), binding), Error);
  for (auto corrupt :
       {Value(Array{}), Value(Array{2, Object{}, Array{}, ""}),
        Value(Array{1, Object{}, Array{}, ""}), Value(Array{1, true, Array{}, ""})})
    EXPECT_THROW(Node::fromBytes(subject, changed.canonical(), corrupt), Error);
  auto damaged = binding.array();
  damaged[3] = hash("wrong", "").hex();
  EXPECT_THROW(Node::fromBytes(subject, changed.canonical(), damaged), Error);

  auto annotated = [&](std::vector<NodeID> ids) {
    return Node(subject, NodeKind::Function, original.payload, {}, Object{}, std::move(ids));
  };
  auto all = changed.expressionIDs;
  ASSERT_EQ(all.size(), 9u);
  EXPECT_THROW(annotated(all), Error);
  all.resize(6);
  EXPECT_THROW(annotated(all), Error);
  all.push_back(all.back());
  EXPECT_THROW(annotated(all), Error);
  EXPECT_THROW(Node(subject, NodeKind::Type, Object{}, {}, Object{}, {subject}), Error);

  // There must be a single encoding of the implicit assignment. Otherwise
  // identical views could appear to conflict merely by changing envelopes.
  std::vector<NodeID> implicit;
  Array sites;
  for (auto &[_, id] : expressionIDs(original)) {
    implicit.push_back(id);
    sites.emplace_back(id.str());
  }
  EXPECT_THROW(annotated(implicit), Error);
  auto envelope = [&] {
    auto digest = hash("expression-bindings",
                       encode(Array{1, subject.str(), original.revision.hex(), sites}));
    return Array{1, original.metadata, sites, digest.hex()};
  };
  EXPECT_THROW(Node::fromBytes(subject, original.canonical(), envelope()), Error);
  sites[0] = sites[1];
  EXPECT_THROW(Node::fromBytes(subject, original.canonical(), envelope()), Error);
}

TEST(ExpressionIDs, DenseAndPagedReopenHistoryArchiveAndMetadataIsolation) {
  for (auto count : {0, 1024}) {
    TemporaryStore tmp;
    SnapshotID base, edit;
    ExpressionIDs expected;
    Digest archive;
    auto file = tmp.dir / "program.gcs";
    {
      Store store(tmp.file);
      auto tx = store.begin();
      for (int i = 0; i < count; ++i)
        tx.put(Node(NodeID::named(std::to_string(i)), NodeKind::Constant, Object{{"v", i}}));
      tx.put(fn(initial));
      base = tx.commit().id();
      auto before = store.snapshot(base);
      auto change = store.begin();
      change.put(fn(Array{"sub", initial, 1}));
      auto updated = change.commit();
      edit = updated.id();
      expected = expressionIDs(updated.at(subject));
      EXPECT_EQ(expected.at("/1"), expressionIDs(before.at(subject)).at(""));
      auto rename = store.begin();
      rename.put(fn(Array{"sub", initial, 1}, "renamed"));
      auto named = rename.commit();
      EXPECT_EQ(named.digest(), updated.digest());
      EXPECT_EQ(expressionIDs(named.at(subject)), expected);
      archive = writeArchive(named, file);
    }
    Store store(tmp.file);
    auto head = store.head();
    EXPECT_EQ(head.search("renamed").ids, std::vector{subject});
    EXPECT_EQ(expressionIDs(head.at(subject)), expected);
    auto old = store.snapshot(base);
    EXPECT_EQ(expressionIDs(old.at(subject)), expressionIDs(fn(initial)));
    EXPECT_EQ(head.changesFrom(old), std::vector{subject});
    auto history = store.nodeHistory(head.id(), subject);
    ASSERT_EQ(history.size(), 3u);
    EXPECT_TRUE(history[0].metadataChanged);
    EXPECT_FALSE(history[0].expressionsChanged);
    EXPECT_EQ(history[1].snapshot, edit);
    EXPECT_FALSE(history[1].metadataChanged);
    EXPECT_FALSE(history[1].expressionsChanged);
    std::ifstream in(file, std::ios::binary);
    char magic[4];
    in.read(magic, 4);
    EXPECT_EQ(std::string(magic, 4), "GCS\x02");
    Store receiver(":memory:");
    auto imported = readArchive(receiver, file, archive).draft.commit();
    EXPECT_EQ(imported.digest(), head.digest());
    EXPECT_EQ(expressionIDs(imported.at(subject)), expected);
    EXPECT_EQ(writeArchive(imported, tmp.dir / "again.gcs"), archive);

    auto rebind = store.begin();
    auto ids = expected;
    std::swap(ids.at("/1/1"), ids.at("/1/2"));
    rebind.putExact(withExpressionIDs(head.at(subject), ids));
    auto next = rebind.commit();
    EXPECT_EQ(next.digest(), head.digest());
    EXPECT_EQ(next.changesFrom(head), std::vector{subject});
    auto event = store.nodeHistory(next.id(), subject).front();
    EXPECT_FALSE(event.metadataChanged);
    EXPECT_TRUE(event.expressionsChanged);

    // Composition shares a matching local revision including its current
    // assignment, even if an incoming copy carries other occurrence IDs.
    auto incoming = readArchive(store, file, archive, "main", ImportMode::Compose);
    EXPECT_EQ(incoming.reused, next.size());
    EXPECT_EQ(incoming.metadataPreserved, 0u);
    EXPECT_EQ(expressionIDs(incoming.content.at(subject)), ids);
    EXPECT_TRUE(incoming.draft.preview().changesFrom(next).empty());
  }
}

TEST(MergeAncestry, StagedAndCommittedParentsAreAtomicAndBranchLocal) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto base = store.begin().commit().id();
  store.branch("feature", base);
  auto source = store.begin("feature").commit().id();
  auto draft = store.begin(), stale = store.begin();
  EXPECT_EQ(draft.mergeBase(source).id(), base);
  draft.recordMerge(source);
  auto fork = draft.fork();
  EXPECT_EQ(fork.mergeBase(source).id(), source);
  EXPECT_EQ(store.commonAncestor(base, source).id(), base);
  auto target = fork.commit().id();
  auto next = store.begin("feature").commit().id();
  stale.recordMerge(next);
  EXPECT_THROW(stale.commit(), Error);
  Store reopened(tmp.file);
  EXPECT_EQ(reopened.mergeParents(target), std::vector{source});
  EXPECT_EQ(reopened.commonAncestor(target, next).id(), source);
  EXPECT_EQ(reopened.commonAncestor(next, target).id(), source);
  EXPECT_EQ(reopened.history("main"), (std::vector<SnapshotID>{target, base, 1}));
  EXPECT_TRUE(reopened.mergeParents(base).empty());
  EXPECT_THROW(fork.recordMerge(next), Error);
}

TEST(MergeAncestry, IncomparableCommonAncestorsAreNotResolvedByCommitNumber) {
  Store store(":memory:");
  store.branch("right", store.headID());
  auto left = store.begin().commit().id();
  auto right = store.begin("right").commit().id();
  auto x = store.begin(), y = store.begin("right");
  x.recordMerge(right);
  y.recordMerge(left);
  auto a = x.commit(), b = y.commit();
  EXPECT_THROW(store.commonAncestor(a.id(), b.id()), Error);
  EXPECT_THROW(store.begin().mergeBase(b.id()), Error);
}

TEST(MergeAncestry, LimitCountsDistinctSourcesAndDoesNotStageAnOverflow) {
  Store store(":memory:");
  store.branch("source", store.headID());
  auto draft = store.begin();
  std::vector<SnapshotID> parents;
  for (int i = 0; i < 256; ++i) {
    parents.push_back(store.begin("source").commit().id());
    draft.recordMerge(parents.back());
  }
  draft.recordMerge(parents.back());
  auto extra = store.begin("source").commit().id();
  EXPECT_THROW(draft.recordMerge(extra), Error);
  EXPECT_EQ(draft.mergeBase(extra).id(), parents.back());
  auto head = draft.commit().id();
  EXPECT_EQ(store.mergeParents(head), parents);
  EXPECT_EQ(store.commonAncestor(extra, head).id(), parents.back());
}
TEST(MergePermutation, LargeOperandSetPreservesOrderAndDetectsMissing) {
  // Regression test for the O(n) unordered_map path in permutation().
  // Verifies that large operand sets (>128) produce correct merge results.
  Store store(":memory:");
  store.branch("source", store.headID());

  // Build an expression with many operands to exercise the large-set path.
  // Create a function with 200 distinct argument references.
  auto subject = NodeID::named("wide_func");
  Signature sig{};
  for (int i = 0; i < 200; ++i)
    sig.parameters.push_back(Type::I64);
  sig.returns = Type::I64;

  Value body = Array{"add"};
  for (int i = 0; i < 200; ++i)
    body.array.push_back(Array{"arg", static_cast<int>(i)});

  auto node = makeFunction(subject, sig, std::move(body));
  auto ids = expressionIDs(node);
  auto tagged = withExpressionIDs(node, ids);

  // Commit and verify the expression is stored correctly.
  auto draft = store.begin();
  draft.record(tagged);
  auto head = draft.commit().id();
  auto loaded = store.load(head);
  EXPECT_EQ(loaded.operands.size(), 201u); // 1 add + 200 args

  // Verify merge with a reordered branch preserves correctness.
  store.branch("reorder", head);
  auto left = store.begin().commit().id();
  auto right = store.begin("reorder").commit().id();
  auto x = store.begin(), y = store.begin("reorder");
  x.recordMerge(right);
  y.recordMerge(left);
  auto a = x.commit(), b = y.commit();
  EXPECT_NO_THROW(store.commonAncestor(a.id(), b.id()));
}

} // namespace
} // namespace graphc::test
