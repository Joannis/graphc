#include "graphc/Verification/Component.h"
#include "../TestStore.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Verification.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const NodeID base = NodeID::named("base"), helper = NodeID::named("helper"),
             outside = NodeID::named("outside"), rule = NodeID::named("rule"),
             pin = NodeID::named("pin"), module = NodeID::named("public"),
             proof = NodeID::named("proof"), test = NodeID::named("test");
const Signature sig{{}, Type::I64};

Snapshot project(const std::string &filename) {
  Store store(filename);
  auto tx = store.begin();
  for (int i = 0; i < 1100; ++i)
    tx.put(Node(NodeID::named(std::to_string(i)), NodeKind::Constant, Object{{"value", i}}));
  tx.put(makeFunction(helper, sig, 1));
  tx.put(makeFunction(base, sig, Array{"call", helper.str()}));
  tx.put(makeFunction(outside, sig, Array{"call", base.str()}));
  tx.put(makeTest(test, helper, {}, 1));
  tx.put(makeTest(NodeID::named("private test"), outside, {}, 1));
  tx.put(makeContract(rule, helper, true, true));
  auto contract = makeContract(pin, base, true, true, {rule});
  tx.put(contract);
  tx.put(makeProof(proof, rule));
  tx.put(makeContract(NodeID::named("consumer"), outside, true, true, {pin}));
  tx.put(Module{{{"compute", Export{base, sig, {{pin, contract.revision}}}}}}.node(module));
  auto source = tx.commit();
  EXPECT_THROW(componentRoot(source), Error);
  EXPECT_THROW(moduleSnapshot(source, outside), Error);
  EXPECT_THROW(source.subset(std::array{module, base}), Error);
  EXPECT_THROW(source.subset(std::array{NodeID::named("missing")}), Error);
  auto selected = moduleSnapshot(source, module);
  EXPECT_EQ(selected.id(), 0);
  EXPECT_EQ(selected.size(), 7u);
  EXPECT_EQ(selected.digest(), moduleSnapshot(store.head(), module).digest());
  auto edit = store.begin();
  edit.put(makeTest(test, helper, {}, 0));
  edit.put(makeTest(NodeID::named("another"), helper, {}, 1));
  EXPECT_NE(selected.digest(), moduleSnapshot(edit.preview(), module).digest());
  EXPECT_EQ(moduleSnapshot(edit.preview(), module).size(), 8u);
  return selected;
}

TEST(Component, PagedProjectionOmitsCallersAndOwnsItsImmutableBindings) {
  TemporaryStore tmp;
  auto component = project(tmp.file);
  EXPECT_EQ(componentRoot(component), module);
  EXPECT_EQ(publicExports(component).resolve("compute"), base);
  EXPECT_FALSE(component.find(outside));
  for (auto id : {base, helper, rule, pin, test, proof, module})
    EXPECT_EQ(component.at(id).id, id);
  EXPECT_EQ(component.incoming(base).size(), 2u);
  Store cache(":memory:");
  Engine engine(cache, component);
  registerVerification(engine, Target::native(), Runner{GRAPHC_RUNNER});
  auto report = verify(engine, Policy::Critical);
  EXPECT_TRUE(report.ok());
  EXPECT_EQ(report.checked, 2u);
  EXPECT_EQ(report.evidence.size(), 4u);
}

TEST(Component, CyclesAndAliasesProduceOneBindingPerNode) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(base, sig, Array{"call", helper.str()}));
  tx.put(makeFunction(helper, sig, Array{"call", base.str()}));
  tx.put(Module{{{"one", Export{base, sig}}, {"two", Export{base, sig}}}}.node(module));
  auto source = tx.commit();
  auto subset = moduleSnapshot(source, module);
  EXPECT_EQ(componentRoot(subset), module);
  EXPECT_EQ(subset.size(), 3u);
  EXPECT_EQ(subset.digest(), source.digest());
  EXPECT_EQ(subset.resolved(), source.resolved());
  auto extra = store.begin();
  extra.put(Module{{{"other", Export{helper, sig}}}}.node(NodeID::named("second")));
  EXPECT_THROW(componentRoot(extra.preview()), Error);
  EXPECT_EQ(moduleSnapshot(extra.preview(), module).digest(), subset.digest());
}
} // namespace
} // namespace graphc::test
