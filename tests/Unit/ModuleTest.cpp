#include "graphc/Semantics/Module.h"
#include "../TestStore.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const NodeID subject = NodeID::named("library.function"),
             contract = NodeID::named("library.claim"),
             library = NodeID::named("library.module");
const Signature unary{{Type::I64}, Type::I64};
const Value x = Array{"arg", 0};
const Node guarantee = makeContract(contract, subject, true, Array{"eq", x, Array{"result"}});
const Export binding{subject, unary, {{contract, guarantee.revision}}};
const Module exports{{{"identity", binding}, {"apply", binding}}, "apply"};

TEST(Module, CanonicalExportsAndEdges) {
  auto node = exports.node(library);
  EXPECT_EQ(Module::parse(node.payload).payload(), node.payload);
  EXPECT_EQ(node.dependencies.size(), 2u);
  EXPECT_EQ(node.dependencies, exports.dependencies());
  EXPECT_NE(node.fingerprint(DependencyKind::ABI),
            Module{exports.exports}.node(library).fingerprint(DependencyKind::ABI));
  for (auto label : {"", "x__z", "x\n", "_untrusted", "9", "a?", "a/b"}) {
    Module invalid{{{label, binding}}};
    EXPECT_THROW(invalid.node(library), Error);
    EXPECT_THROW(cExportName(label), Error);
  }
  Module missing{{{"api", binding}}, "other"};
  EXPECT_THROW(missing.node(library), Error);
  auto invalid = node.payload.object();
  invalid["unknown"] = true;
  EXPECT_THROW(Module::parse(invalid), Error);
  invalid = node.payload.object();
  invalid["format"] = "graphc.exports/2";
  EXPECT_TRUE(Module::reserved(invalid));
  EXPECT_THROW(Module::parse(invalid), Error);
  EXPECT_FALSE(Module::reserved(Object{{"format", 1}}));
  Module many;
  for (int i = 0; i < 257; ++i)
    many.exports.emplace("alias" + std::to_string(i), binding);
  EXPECT_THROW(many.node(library), Error);
}

Transaction stage(Store &store) {
  auto tx = store.begin();
  tx.put(makeFunction(subject, unary, x));
  tx.put(guarantee);
  tx.put(exports.node(library));
  return tx;
}

TEST(Module, RejectsInconsistentNativeOrArchivedBindings) {
  Store store(":memory:");
  auto tx = stage(store);
  auto reject = [&] {
    auto snapshot = tx.preview();
    EXPECT_THROW(selectEntry(snapshot), Error);
    for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
      Engine engine(store, snapshot, mode);
      registerVerification(engine, Target::native(), Runner{GRAPHC_RUNNER});
      EXPECT_THROW(publicExports(engine), Error);
      auto report = verify(engine, Policy::Default);
      EXPECT_FALSE(report.ok());
      EXPECT_FALSE(report.diagnostics.empty());
    }
  };
  tx.put(Node(library, NodeKind::Module, exports.payload()));
  reject();
  tx.put(Node(
      library, NodeKind::Module, exports.payload(),
      {{subject, DependencyKind::Implementation}, {contract, DependencyKind::Contract}}));
  reject();
  tx.put(exports.node(library));
  tx.put(makeContract(contract, subject, true, true));
  reject();
  tx.put(guarantee);
  tx.put(makeFunction(subject, {{Type::I64}, Type::I64, {true, false}}, x));
  reject();
  tx.put(makeFunction(subject, unary, x));
  auto other = NodeID::named("other.function");
  tx.put(makeFunction(other, unary, x));
  auto wrong = binding;
  wrong.target = other;
  tx.put(Module{{{"apply", wrong}}}.node(library));
  reject();
}

TEST(Module, ReadsAbiAndExactGuaranteesButNoBodiesOrNames) {
  TemporaryStore tmp;
  Digest digest;
  {
    Store store(tmp.file);
    auto snapshot = stage(store).commit();
    Engine engine(store, snapshot);
    registerSemantics(engine);
    auto table = publicExports(engine);
    EXPECT_EQ(table.resolve({}), subject);
    EXPECT_EQ(table.resolve("identity"), subject);
    EXPECT_EQ(engine.stats("check_module").executions, 1u);
    digest = table.digest;
  }
  Store store(tmp.file);
  auto tx = store.begin();
  tx.put(makeFunction(subject, unary, Array{"add", x, 0}, Object{{"name", "internal"}}));
  tx.put(makeFunction(NodeID::named("imposter"), unary, 99, Object{{"name", "apply"}}));
  tx.put(Node(NodeID::named("other.module"), NodeKind::Module, Object{{"format", "other"}}));
  auto snapshot = tx.commit();
  EXPECT_NO_THROW(authorize(tx.base(), snapshot, Access::Implementation));
  Engine engine(store, snapshot);
  registerSemantics(engine);
  EXPECT_EQ(publicExports(engine).digest, digest);
  EXPECT_EQ(engine.stats("check_module").reused, 1u);
  EXPECT_EQ(engine.stats("check_module").executions, 0u);
  EXPECT_EQ(selectEntry(snapshot), subject);
  EXPECT_EQ(selectEntry(snapshot, {}, "apply"), subject);
  EXPECT_THROW(selectEntry(snapshot, {}, "internal"), Error);
  auto change = store.begin();
  change.put(Module{exports.exports}.node(library));
  auto noEntry = change.preview();
  EXPECT_THROW(authorize(snapshot, noEntry, Access::Implementation), Error);
  EXPECT_NE(publicExports(noEntry).digest, digest);
  EXPECT_THROW(selectEntry(noEntry), Error);
  EXPECT_EQ(selectEntry(noEntry, {}, "apply"), subject);
  EXPECT_EQ(selectEntry(noEntry, subject), subject);
}
} // namespace
} // namespace graphc::test
