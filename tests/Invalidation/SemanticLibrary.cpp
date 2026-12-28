#include "../../lib/Library/Dataflow.h"
#include "../TestStore.h"
#include "graphc/API/Session.h"
#include "graphc/Packages/Native.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Component.h"
#include "graphc/Verification/Library.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {

const Signature unary{{Type::I64}, Type::I64};
const Value x = Array{"arg", 0}, out = Array{"result"};
const Runner runner{GRAPHC_RUNNER};
const auto subject = NodeID::named("library identity");
const auto law = NodeID::named("library identity law");
const auto fixture = NodeID::named("library identity example");

TEST(NativePackage, ComposedStatusRetainsItsHandlingObligation) {
  Store store(":memory:");
  auto predicate = NodeID::named("checked predicate");
  auto pipeline = NodeID::named("sequential status");
  auto dataflow = NodeID::named("selected status");
  auto consumer = NodeID::named("discard status");
  Signature sig{{Type::I64}, Type::Bool};
  sig.failure = "false";
  auto tx = store.begin();
  tx.put(makeFunction(subject, unary, x));
  tx.put(makeFunction(predicate, sig, Array{"ge", x, 0}));
  auto input = tx.commit();

  // The pipeline uses the final step. The schedule keeps an earlier
  // result live while an independent step runs.
  Object step{{"args", Array{x}}};
  Object request{{"params", Array{"i64"}},
                 {"output", "bool"},
                 {"result_step", 0},
                 {"steps", Array{step, step}}};
  request["steps"] = library::normalizeSteps(request);
  auto compose = store.begin();
  compose.put(library::pipeline(input, pipeline, std::array{subject, predicate}));
  compose.put(library::dataflow(input, dataflow, std::array{predicate, subject}, request));
  auto snapshot = compose.commit();

  for (auto entry : {pipeline, dataflow}) {
    EXPECT_EQ(readSignature(snapshot, entry).failure, "false");
    auto draft = store.begin();
    draft.put(makeFunction(consumer, unary, Array{"let", Array{"call", entry.str(), x}, 0}));
    auto unchecked = draft.preview();
    for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
      Engine engine(store, unchecked, mode);
      registerVerification(engine, Target::native(), runner);
      EXPECT_NO_THROW((void)engine.run("type_check", entry));
      try {
        (void)engine.run("type_check", consumer);
        FAIL() << "composed caller discarded a status";
      } catch (const Error &error) {
        EXPECT_EQ(error.code, "unchecked_result");
        EXPECT_EQ(error.node, consumer.str());
      }
    }
  }
}

TEST(NativePackage, EffectProfileTracksNativeCleanupAndReusesReplay) {
  Store store(":memory:");
  auto handle = packages::nativeHandle();
  Signature sig{{}, handle, {}, {{"db.open", {{}, handle}}}};
  Value token = Object{{"generation", 1}, {"nonce", 2}};
  Object row{{"case", 0}, {"name", "db.open"}, {"args", Array{}}, {"result", token}};
  Value replay = Object{{"format", ReplayFormat},
                        {"capabilities", capabilityTable(sig.capabilities)},
                        {"calls", Array{row}}};
  auto tx = store.begin();
  tx.put(makeFunction(subject, sig, Array{"external", "db.open"}));
  tx.put(makeTest(fixture, subject, {}, token, Object{}, TestSuite::Unit, nullptr, nullptr,
                  &replay));
  auto records = [&](std::string cleanup) {
    Object open{{"interface", sig.value()},
                {"effects", Array{}},
                {"ownership", Object{{"mode", "create"}, {"resource", "db"}}}};
    Object close{{"interface", CallInterface{{handle}, Type::Bool}.value()},
                 {"effects", Array{std::move(cleanup)}},
                 {"ownership", Object{{"mode", "release"}, {"resource", "db"}}}};
    Object native{{"abi", packages::NativeABI},
                  {"library", "db"},
                  {"version", "1"},
                  {"assumptions", Array{"Trust the adapter."}},
                  {"targets", packages::adapterTargets()},
                  {"operations", Object{{"db.open", open}, {"db.close", close}}}};
    return library::bindings(subject, sig,
                             Object{{"key", "db.open"},
                                    {"description", "Open a database."},
                                    {"targets", packages::adapterTargets()},
                                    {"external", native}},
                             std::array{fixture}, nullptr);
  };
  auto nodes = records("memory.write");
  auto app = nodes[2].id;
  auto impl = nodes.back().id;
  for (auto &node : nodes)
    tx.put(node);
  auto before = tx.commit();
  Engine cold(store, before);
  registerVerification(cold, Target::native(), runner);
  ASSERT_TRUE(verify(cold).ok());
  auto binding = cold.run("library_binding", impl);
  auto native = cold.run("library_profile", subject, app.str());
  auto worker = cold.run("library_profile", subject);
  EXPECT_NE(native.identity, worker.identity);
  EXPECT_EQ(decode(native.bytes).at("effects"),
            Value(Array{"external.db.open", "memory.write", "random.read"}));
  EXPECT_EQ(decode(native.bytes).at("sites"), Value(Array{"external.db.open"}));
  EXPECT_EQ(decode(worker.bytes).at("sites"),
            Value(Array{"external.db.open", "process.spawn"}));
  auto edit = store.begin();
  edit.put(records("filesystem.write")[2]);
  auto after = edit.commit();
  Engine warm(store, after), fresh(store, after, CacheMode::Disabled);
  for (auto *engine : {&warm, &fresh}) {
    registerVerification(*engine, Target::native(), runner);
    auto changed = engine->run("library_profile", subject, app.str());
    EXPECT_EQ(changed.identity, native.identity);
    EXPECT_NE(changed.output, native.output);
    EXPECT_EQ(decode(changed.bytes).at("effects"),
              Value(Array{"external.db.open", "filesystem.write", "random.read"}));
    EXPECT_EQ(engine->run("library_profile", subject).output, worker.output);
    EXPECT_NE(engine->run("library_binding", impl).output, binding.output);
    ASSERT_TRUE(verify(*engine).ok());
    EXPECT_EQ(engine->events("external_call"), 0u);
  }
  EXPECT_EQ(warm.stats("library_profile").executions, 1u);
  EXPECT_EQ(warm.stats("type_check").executions, 0u);
  EXPECT_EQ(warm.events("external_replayed"), 0u);
  EXPECT_EQ(fresh.events("external_replayed"), 1u);
  EXPECT_EQ(warm.run("library_binding", impl).bytes,
            fresh.run("library_binding", impl).bytes);
}

struct SemanticLibrary : ::testing::Test {
  TemporaryStore tmp;
  Store store{tmp.file};
  Session api{store, {.runner = runner, .access = Access::Specification}};
  Node contract = makeContract(law, subject, true, Array{"eq", out, x});
  std::vector<Node> members = library::bindings(subject, unary,
                                                Object{{"key", "example.identity"},
                                                       {"description", "Keep the input."},
                                                       {"properties", Array{"identity"}}},
                                                std::array{fixture}, &contract);

  void SetUp() override {
    auto tx = store.begin();
    tx.put(makeFunction(subject, unary, x));
    tx.put(contract);
    tx.put(makeTest(fixture, subject, {1}, 1));
    for (auto &node : members)
      tx.put(node);
    (void)tx.commit();
  }

  Value plan(Array extra = {}) {
    extra.emplace_back("formal_proof");
    auto plan =
        api.call("stdlib.specialize", Object{{"params", Array{"i64"}},
                                             {"output", "i64"},
                                             {"effects", Array{}},
                                             {"properties", Array{"identity"}},
                                             {"evidence", extra},
                                             {"constraints", Object{{"allocations", 0}}}});
    EXPECT_EQ(plan.at("status"), Value("compatible"));
    auto tx = api.call("graph.begin").at("tx");
    api.call("graph.batch", Object{{"tx", tx}, {"changes", plan.at("changes")}});
    EXPECT_EQ(api.call("graph.commit", Object{{"tx", tx}}).at("ok"), Value(true));
    return plan;
  }

  // Verify a changed snapshot in an already populated store and from scratch.
  void stale(const Snapshot &snapshot, NodeID entry) {
    for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
      Engine engine(store, snapshot, mode);
      registerVerification(engine, Target::native(), runner);
      auto report = verifyTarget(engine, entry);
      ASSERT_FALSE(report.ok());
      ASSERT_FALSE(report.diagnostics.empty());
      const auto &code = report.diagnostics.front().at("error");
      EXPECT_TRUE(code == "stale_resolution" || code == "library") << code.string();
    }
  }
};

TEST_F(SemanticLibrary, RecordsHaveCheckedKindsEdgesAndSubjects) {
  auto before = store.head();
  library::validate(before);
  ASSERT_EQ(members.size(), 5u);
  for (auto &member : members) {
    EXPECT_TRUE(library::reserved(member.payload));
    auto data = member.payload.object();
    data["unrecognized"] = true;
    EXPECT_THROW(library::record(member.id, data), Error);
    auto tx = store.begin();
    auto wrong =
        member.kind == NodeKind::Interface ? NodeKind::Operation : NodeKind::Interface;
    auto other = NodeID::named("wrong record kind");
    tx.put(Node(other, wrong, member.payload, member.dependencies));
    EXPECT_THROW(library::validate(tx.preview()), Error);
    tx.erase(other);
    auto tag = member.payload.at("format").string();
    Node disguised(NodeID::named("unrelated kind"), NodeKind::External, member.payload,
                   member.dependencies);
    EXPECT_FALSE(library::is(disguised, tag));
    tx.put(disguised);
    EXPECT_THROW(library::validate(tx.preview()), Error);
    tx.erase(disguised.id);
    if (!member.dependencies.empty()) {
      tx.put(Node(member.id, member.kind, member.payload));
      EXPECT_THROW(library::validate(tx.preview()), Error);
    }
  }
  auto &evidence = members[3];
  auto bad = evidence.payload.object();
  bad["format"] = "graphc.evidence/2";
  EXPECT_TRUE(library::reserved(bad));
  EXPECT_THROW(library::record(evidence.id, bad), Error);
  bad["format"] = library::Evidence;
  auto independent = store.begin();
  auto local = NodeID::named("unattached verification record");
  bad["obligations"] = Array{subject.str()};
  independent.put(library::record(local, bad));
  EXPECT_THROW(library::validate(independent.preview()), Error);
  bad["obligations"] = Array{};
  bad["challenges"] = Array{Object{{"requires", true}, {"ensures", true}}};
  independent.put(library::record(local, bad));
  EXPECT_THROW(library::validate(independent.preview()), Error);
  independent.erase(local);
  for (size_t i = 0; i <= library::MaxRetainedChallenges; ++i) {
    auto question = library::retainedChallenge(
        subject, Object{{"requires", true}, {"ensures", Array{"eq", out, i}}});
    independent.put(question);
    if (i < library::MaxRetainedChallenges) {
      EXPECT_NO_THROW(library::validate(independent.preview()));
    }
  }
  EXPECT_THROW(library::validate(independent.preview()), Error);
  auto tx = store.begin();
  const auto other = NodeID::named("unrelated function");
  tx.put(makeFunction(other, unary, x));
  tx.put(makeTest(fixture, other, {1}, 1));
  EXPECT_THROW(library::validate(tx.preview()), Error);
  bad["obligations"] = Array{law.str()};
  tx.put(library::record(evidence.id, bad));
  EXPECT_THROW(library::validate(tx.preview()), Error);
  EXPECT_EQ(store.head().digest(), before.digest());
}

TEST_F(SemanticLibrary, ProjectionUsesTypedConjunctsAndNeverCastsLiterals) {
  auto selected = NodeID::named("library.length");
  Signature count{{Type::view(Type::string())}, Type::I64, {.memory = true}};
  Value length = Array{"length", x};
  auto definition = makeFunction(selected, count, length);
  auto positive = Array{"ge", out, 0};
  auto claim = makeContract(NodeID::named("count.law"), selected, true,
                            Array{"and", Array{"eq", out, length}, positive});
  auto sample = makeTest(NodeID::named("count.test"), selected, {"a"}, 1);
  auto tx = store.begin();
  tx.put(definition);
  tx.put(sample);
  tx.put(claim);
  for (auto &node : library::bindings(
           selected, count, Object{{"key", "example.count"}, {"description", "Scalar count"}},
           std::array{sample.id}, &claim))
    tx.put(node);
  (void)tx.commit();
  auto run = [&](Session &session, std::string type, int value) {
    return session.call("stdlib.check_compatibility",
                        Object{{"id", selected.str()},
                               {"ensures", Array{"ge", out, Array{"literal", type, value}}},
                               {"verbose", true}});
  };
  Session fresh(store, {.runner = runner, .cache = CacheMode::Disabled});
  auto cold = run(api, "i64", 0);
  auto warm = run(api, "i64", 0);
  auto independent = run(fresh, "i64", 0);
  EXPECT_EQ(cold.at("items").array().front().at("status"), Value("compatible"));
  EXPECT_EQ(warm.at("items"), independent.at("items"));
  EXPECT_EQ(warm.at("stats").at("queries").at("contract_implication").at("reused").integer(),
            1);
  EXPECT_EQ(warm.at("stats").at("solver_checks").integer(), 0);
  EXPECT_EQ(independent.at("stats").at("query_reused").integer(), 0);
  for (auto [type, n] : {std::pair{"u64", 0}, std::pair{"i32", 0}, std::pair{"i64", 1}}) {
    auto invalid = run(api, type, n);
    EXPECT_EQ(invalid.at("items").array().front().at("status"), Value("unknown"));
    EXPECT_EQ(invalid.at("items"), run(fresh, type, n).at("items"));
  }
}

TEST_F(SemanticLibrary, FreshArenaBoundsAreNeverStageSummaries) {
  const auto allocator = NodeID::named("library.allocate");
  Signature sig{{}, Type::I64, {.memory = true}};
  auto tx = store.begin();
  tx.put(makeFunction(allocator, sig, Array{"try_alloc", Array{"alloc", "bytes", 1}, 0, 0}));
  auto bound = makeContract(NodeID::named("allocator.bound"), allocator, true,
                            Array{"le", Array{"memory_peak"}, 49});
  auto sample = makeTest(NodeID::named("allocator.test"), allocator, {}, 0);
  tx.put(bound);
  tx.put(sample);
  for (auto &node : library::bindings(
           allocator, sig,
           Object{{"key", "example.allocate"}, {"description", "Try allocating a byte."}},
           std::array{sample.id}, &bound))
    tx.put(node);
  (void)tx.commit();
  Object hard{{"id", allocator.str()},
              {"constraints", Object{{"maximum_auxiliary_memory", 49}}}};
  Session disabled(store, {.runner = runner, .cache = CacheMode::Disabled});
  auto check = [&](Session &session) {
    auto answer = session.call("stdlib.select_implementation", hard);
    auto &memory = answer.at("selected").at("resources").at("auxiliary_memory");
    EXPECT_EQ(memory.at("scope"), Value("fresh_arena"));
    EXPECT_EQ(memory.at("upper"), Value(49));
    for (const auto &request :
         {hard, Object{{"id", allocator.str()}, {"evidence", Array{"memory_analysis"}}}}) {
      auto plan = session.call("stdlib.specialize", request);
      EXPECT_EQ(plan.at("status"), Value("compatible"));
      EXPECT_EQ(plan.at("resources").at("auxiliary_memory").at("upper"), Value(49));
      EXPECT_EQ(plan.at("resource_evidence"),
                plan.at("resolution").at("manifest").at("bounds"));
      const auto &proof = plan.at("evidence").array().front();
      EXPECT_EQ(proof.at("status"), Value("proven"));
      EXPECT_EQ(proof.at("details").at("expanded_obligations"), Value(Array{bound.id.str()}));
    }
    return answer;
  };
  auto cold = check(api), warm = check(api), fresh = check(disabled);
  EXPECT_EQ(cold.at("selected"), warm.at("selected"));
  EXPECT_EQ(warm.at("selected"), fresh.at("selected"));
  EXPECT_EQ(warm.at("stats").at("solver_checks").integer(), 0);
  EXPECT_GT(fresh.at("stats").at("solver_checks").integer(), 0);
  // An author cannot upgrade a structural wrapper to an entry-only bound
  // by adding a constraint directly to an otherwise valid manifest.
  auto structural = api.call("stdlib.specialize", Object{{"id", allocator.str()}});
  ASSERT_EQ(structural.at("status"), Value("compatible"));
  auto draft = api.call("graph.begin").at("tx");
  api.call("graph.batch", Object{{"tx", draft}, {"changes", structural.at("changes")}});
  EXPECT_EQ(api.call("graph.commit", Object{{"tx", draft}}).at("ok"), Value(true));
  auto patched = store.begin();
  auto manifest = NodeID::parse(structural.at("resolution").at("id").string());
  auto data = patched.find(manifest)->payload.object();
  auto inputs = data.at("request").object();
  inputs["constraints"] = hard.at("constraints");
  data["request"] = inputs;
  patched.put(library::record(manifest, data));
  stale(patched.preview(), NodeID::parse(structural.at("entry").string()));
  // Changing the allocation keeps the signature and claim. Its proof
  // must be rechecked before using the bound in another selection.
  auto edit = store.begin();
  edit.put(
      makeFunction(allocator, sig, Array{"try_alloc", Array{"alloc", "bytes", 2}, 0, 0}));
  (void)edit.commit();
  auto changed = api.call("stdlib.select_implementation", hard);
  EXPECT_TRUE(changed.at("selected").isNull());
  EXPECT_GT(changed.at("stats").at("solver_checks").integer(), 0);
  EXPECT_EQ(changed.at("excluded"),
            disabled.call("stdlib.select_implementation", hard).at("excluded"));
}

TEST_F(SemanticLibrary, ManifestRechecksEvidenceRequirementsAndWrapperTheorem) {
  auto selected = plan({"unit", "target_validation"});
  auto entry = NodeID::parse(selected.at("entry").string());
  auto manifest = NodeID::parse(selected.at("resolution").at("id").string());
  const auto before = store.head();
  const auto &data = before.at(manifest).payload;
  const auto &pin = data.at("contract");
  ASSERT_FALSE(pin.isNull());
  auto original = data.at("steps").array().front().object();
  ASSERT_EQ(original.at("evidence").array().size(), 2u);
  ASSERT_FALSE(original.at("objects").array().empty());
  auto check = [&](Object payload) {
    auto fork = store.begin();
    fork.put(library::record(manifest, payload));
    stale(fork.preview(), entry);
  };
  for (auto field : {"evidence", "objects"}) {
    auto step = original;
    step[field] = Array{};
    auto payload = data.object();
    payload["steps"] = Array{step};
    check(payload);
  }
  for (auto field : {"key", "artifact", "revision"}) {
    auto proof = pin.object();
    proof[field] = std::string(64, '0');
    auto payload = data.object();
    payload["contract"] = proof;
    check(payload);
  }
  auto payload = data.object();
  payload["contract"] = {};
  check(payload);
  for (auto &[key, value] : Object{{"properties", Array{"positive"}},
                                   {"params", Array{"f64"}},
                                   {"target", "cuda"},
                                   {"capability", "other.name"},
                                   {"required_effects", Array{"filesystem.read"}},
                                   {"constraints", Object{{"maximum_latency_ns", 5}}}}) {
    auto request = data.at("request").object();
    request[key] = value;
    payload = data.object();
    payload["request"] = request;
    check(payload);
  }
  auto changed = store.begin();
  changed.put(
      makeContract(NodeID::parse(pin.at("obligation").string()), entry, true, true, {law}));
  stale(changed.preview(), entry);
  EXPECT_EQ(store.head().digest(), before.digest());
}

TEST_F(SemanticLibrary, AChangedSubjectCannotReuseTheSameNegativeResult) {
  Value increment = Array{"add", x, 1};
  auto note = library::retainedChallenge(
      subject, Object{{"requires", true}, {"ensures", Array{"eq", out, increment}}});
  auto known = store.begin();
  known.put(note);
  (void)known.commit();
  auto probe = [&](Session &session, bool changed) -> Value {
    auto tx = session.call("graph.begin").at("tx");
    if (changed)
      session.call("graph.mutate",
                   Object{{"tx", tx}, {"id", subject.str()}, {"body", increment}});
    auto observed =
        session.call("stdlib.get_counterexamples", Object{{"tx", tx}, {"id", note.id.str()}});
    auto eligible = session.call(
        "stdlib.find",
        Object{{"tx", tx}, {"id", subject.str()}, {"properties", Array{"identity"}}});
    EXPECT_EQ(eligible.at("total").integer(), changed ? 0 : 1);
    session.call("graph.abort", Object{{"tx", tx}});
    return observed.at("items").array().front().at("challenges").array().front();
  };
  Session fresh(
      store,
      {.runner = runner, .cache = CacheMode::Disabled, .access = Access::Specification});
  auto before = probe(api, false), warm = probe(api, false);
  EXPECT_EQ(before.at("status"), Value("disproven"));
  EXPECT_EQ(before.at("key"), warm.at("key"));
  EXPECT_EQ(before.at("details"), warm.at("details"));
  EXPECT_EQ(warm.at("stats").at("solver_checks").integer(), 0);
  auto fixed = probe(api, true), independently = probe(fresh, true);
  EXPECT_NE(fixed.at("key"), before.at("key"));
  EXPECT_EQ(fixed.at("status"), Value("proven"));
  EXPECT_GT(fixed.at("stats").at("solver_checks").integer(), 0);
  for (auto field : {"key", "status", "evidence"})
    EXPECT_EQ(fixed.at(field), independently.at(field));
  EXPECT_EQ(independently.at("stats").at("query_reused").integer(), 0);
  EXPECT_EQ(probe(api, false).at("key"), before.at("key"));
}

TEST_F(SemanticLibrary, ImpossibleOrPartialRequestDomainsCannotPassStructuralSelection) {
  for (auto pre : Array{Array{"lt", x, x}, Array{"gt", Array{"div", 1, x}, 0}}) {
    auto result = api.call("stdlib.select_implementation",
                           Object{{"id", subject.str()}, {"requires", pre}});
    EXPECT_TRUE(result.at("selected").isNull());
    EXPECT_EQ(result.at("excluded").array().front().at("status"), Value("unknown"));
  }
}

TEST_F(SemanticLibrary, SelectedEvidenceDependsOnExactTestsAndApplicability) {
  auto selected = plan({"unit"});
  auto entry = NodeID::parse(selected.at("entry").string());
  auto base = store.head();
  auto test = store.begin();
  test.put(makeTest(fixture, subject, {2}, 2));
  stale(test.preview(), entry);
  auto app = store.begin();
  auto data = members[2].payload.object();
  data["targets"] = Array{"unsupported_cpu"};
  app.put(library::record(members[2].id, data));
  stale(app.preview(), entry);
  auto changed = store.begin();
  changed.put(makeFunction(subject, unary, Array{"add", x, 0}));
  stale(changed.preview(), entry);
  for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
    Engine engine(store, base, mode);
    registerVerification(engine, Target::native(), runner);
    ASSERT_TRUE(verifyTarget(engine, entry).ok());
    auto wrong = verifyTarget(engine, entry, 1, Policy::Tested);
    ASSERT_FALSE(wrong.ok());
    EXPECT_EQ(wrong.diagnostics.front().at("error"), Value("stale_resolution"));
  }
}

TEST_F(SemanticLibrary, DataflowRechecksSharedWiringBranchLawAndStepEvidence) {
  const Value guard = Array{"arg", 1}, previous = Array{"step", 0};
  auto row = Type::record({{"left", Type::I64}, {"right", Type::I64}});
  const Value left = Array{"field", x, "left"}, right = Array{"field", x, "right"};
  Object first{{"args", Array{left}}, {"output", "$T"}};
  Object second{{"args", Array{right}},
                {"when", guard},
                {"otherwise", previous},
                {"params", Array{"$T"}},
                {"evidence", Array{"unit"}}};
  Object request{{"params", Array{row.value(), "bool"}},
                 {"output", "$T"},
                 {"ensures", Array{"eq", out, Array{"if", guard, right, left}}},
                 {"effects", Array{}},
                 {"steps", Array{first, second}}};
  auto planned = api.call("stdlib.compose", Object{{"request", request}});
  ASSERT_EQ(planned.at("status"), Value("compatible"));
  EXPECT_EQ(planned.at("bindings").at("T"), Value("i64"));
  auto tx = api.call("graph.begin").at("tx");
  api.call("graph.batch", Object{{"tx", tx}, {"changes", planned.at("changes")}});
  ASSERT_EQ(api.call("graph.commit", Object{{"tx", tx}}).at("ok"), Value(true));
  auto entry = NodeID::parse(planned.at("entry").string());
  auto manifest = NodeID::parse(planned.at("resolution").at("id").string());
  auto before = store.head();
  const auto &data = before.at(manifest).payload;
  const auto &steps = data.at("steps").array();
  EXPECT_EQ(steps[0].at("evidence").array().size(), 1u);
  EXPECT_EQ(steps[1].at("evidence").array().size(), 2u);
  EXPECT_EQ(steps[0].at("implementation"), steps[1].at("implementation"));
  Object instance{{"left", 9}, {"right", 17}};
  Object run{{"id", entry.str()},
             {"inputs", Array{Array{instance, false}, Array{instance, true}}}};
  auto observed = api.call("graph.execute", run);
  EXPECT_EQ(observed.at("results"), Value(Array{9, 17}));
  Session fresh(store, {.runner = runner, .cache = CacheMode::Disabled});
  auto warm = api.call("graph.execute", run), independent = fresh.call("graph.execute", run);
  EXPECT_EQ(warm.at("resolutions"), independent.at("resolutions"));
  EXPECT_EQ(warm.at("results"), independent.at("results"));
  EXPECT_EQ(warm.at("stats").at("solver_checks").integer(), 0);
  EXPECT_GT(independent.at("stats").at("solver_checks").integer(), 0);
  EXPECT_EQ(independent.at("stats").at("query_reused").integer(), 0);

  auto altered = [&](Object update) {
    auto scratch = store.begin();
    auto payload = data.object();
    auto inputs = data.at("request").object();
    inputs["steps"] = Array{first, update};
    payload["request"] = inputs;
    scratch.put(library::record(manifest, payload));
    stale(scratch.preview(), entry);
  };
  for (auto &[key, value] : Object{{"args", Array{left}},
                                   {"otherwise", right},
                                   {"when", Array{"literal", "bool", true}},
                                   {"properties", Array{"positive"}},
                                   {"capability", "different.name"},
                                   {"evidence", Array{"property"}}}) {
    auto replacement = second;
    replacement[key] = value;
    altered(replacement);
  }
  auto forged = data.object();
  forged["format"] = library::Resolution;
  EXPECT_THROW(library::record(manifest, forged), Error);
  // With the same implementation at two sites only the later use asked
  // for this fixture. It must still be in the pinned evidence set.
  auto edited = store.begin();
  edited.put(makeTest(fixture, subject, {4}, 4));
  stale(edited.preview(), entry);
  EXPECT_EQ(before.digest(), store.head().digest());
}

TEST_F(SemanticLibrary, SelectedResultRechecksReturnSourceAndAllLaterCalls) {
  Object initial{{"args", Array{x}}};
  Object later{{"args", Array{Array{"literal", "i64", 42}}}, {"evidence", Array{"unit"}}};
  Object request{{"params", Array{"i64"}},
                 {"output", "i64"},
                 {"steps", Array{initial, later, later}},
                 {"result_step", 0},
                 {"ensures", Array{"eq", out, x}},
                 {"constraints", Object{{"calls", 3}}}};
  auto planned = api.call("stdlib.compose", Object{{"request", request}});
  ASSERT_EQ(planned.at("status"), Value("compatible"));
  auto tx = api.call("graph.begin").at("tx");
  api.call("graph.batch", Object{{"tx", tx}, {"changes", planned.at("changes")}});
  ASSERT_EQ(api.call("graph.commit", Object{{"tx", tx}}).at("ok"), Value(true));
  auto entry = NodeID::parse(planned.at("entry").string());
  auto manifest = NodeID::parse(planned.at("resolution").at("id").string());
  auto data = store.head().at(manifest).payload.object();
  ASSERT_EQ(data.at("format"), Value("graphc.resolution/4"));
  ASSERT_EQ(data.at("bounds"), planned.at("resource_evidence"));
  Object run{{"id", entry.str()}, {"args", Array{9}}};
  Session fresh(store, {.runner = runner, .cache = CacheMode::Disabled});
  auto warm = api.call("graph.execute", run), independent = fresh.call("graph.execute", run);
  EXPECT_EQ(warm.at("result"), Value(9));
  EXPECT_EQ(warm.at("result"), independent.at("result"));
  EXPECT_EQ(warm.at("resolutions"), independent.at("resolutions"));
  EXPECT_EQ(warm.at("resolutions").array()[0].at("result_step"), Value(0));
  EXPECT_EQ(independent.at("stats").at("query_reused").integer(), 0);

  auto altered = [&](Object update) {
    auto scratch = store.begin();
    scratch.put(library::record(manifest, update));
    stale(scratch.preview(), entry);
  };
  auto forged = data;
  auto inputs = data.at("request").object();
  inputs["result_step"] = 1;
  forged["request"] = inputs;
  altered(forged);
  inputs["result_step"] = 2;
  forged["request"] = inputs;
  EXPECT_THROW(library::record(manifest, forged), Error);
  forged = data;
  forged["format"] = library::Bounded;
  EXPECT_THROW(library::record(manifest, forged), Error);
  forged = data;
  forged.erase("bounds");
  altered(forged);
  // Only the suffix depends on this fixture.
  auto edited = store.begin();
  edited.put(makeTest(fixture, subject, {7}, 7));
  stale(edited.preview(), entry);
}

TEST_F(SemanticLibrary, UnselectedTestsAndSearchTermsDoNotInvalidatePinnedResults) {
  auto selected = plan();
  auto entry = selected.at("entry");
  Object request{{"id", entry}, {"verbose", true}};
  auto before = api.call("graph.compile", request);
  auto updated = store.begin();
  updated.put(makeTest(fixture, subject, {2}, 2));
  auto description = members[0].payload.object();
  description["terms"] = Array{"unchanged"};
  updated.put(library::record(members[0].id, description));
  (void)updated.commit();
  auto after = api.call("graph.compile", request);
  Session fresh(store, {.runner = runner, .cache = CacheMode::Disabled});
  auto independent = fresh.call("graph.compile", request);
  for (auto key : {"items", "resolutions"}) {
    EXPECT_EQ(before.at(key), after.at(key));
    EXPECT_EQ(after.at(key), independent.at(key));
  }
  for (auto key : {"solver_checks", "test_executions", "compilation_executions"})
    EXPECT_EQ(after.at("stats").at(key).integer(), 0);
  EXPECT_GT(independent.at("stats").at("solver_checks").integer(), 0);
  EXPECT_EQ(independent.at("stats").at("compilation_executions").integer(), 2);
  EXPECT_EQ(independent.at("stats").at("query_reused").integer(), 0);
  auto verify = api.call("graph.verify", Object{{"verbose", true}});
  ASSERT_EQ(verify.at("ok"), Value(true));
  EXPECT_EQ(verify.at("stats").at("test_executions").integer(), 1);
  EXPECT_EQ(verify.at("stats").at("solver_checks").integer(), 0);
}

Value identityFamily() {
  return Object{{"version", 1},
                {"parameters", Object{{"T", Object{{"requires", "copy"}}}}},
                {"interface", Object{{"params", Array{"$T"}}, {"result", "$T"}}},
                {"example", Object{{"args", Array{0}}, {"expected", 0}}}};
}

TEST_F(SemanticLibrary, ParametricProofIsSharedButInstancesHaveIndependentEvidence) {
  Object data{{"request",
               Object{{"id", members.back().id.str()}, {"declaration", identityFamily()}}}};
  auto proposal = api.call("stdlib.generalize", data);
  ASSERT_EQ(proposal.at("accepted"), Value(true));
  ASSERT_TRUE(proposal.at("authorized").boolean());
  auto family = NodeID::parse(proposal.at("generic").string());
  EXPECT_FALSE(store.head().find(family));
  auto apply = [&](const Value &program) {
    auto tx = api.call("graph.begin").at("tx");
    api.call("graph.batch", Object{{"tx", tx}, {"changes", program.at("changes")}});
    ASSERT_TRUE(api.call("graph.commit", Object{{"tx", tx}}).at("ok").boolean());
  };
  apply(proposal);
  auto pinned = store.head();
  Object requirements{{"generic", family.str()},
                      {"bindings", Object{{"T", "bool"}}},
                      {"properties", Array{"identity"}},
                      {"verbose", true}};
  auto onSnapshot = requirements;
  onSnapshot["snapshot"] = pinned.id();
  auto found = api.call("stdlib.find", onSnapshot);
  ASSERT_EQ(found.at("total"), Value(1));
  EXPECT_EQ(found.at("stats").at("solver_checks"), Value(0));
  auto detached = store.scratch(pinned);
  EXPECT_THROW((void)detached.fork().commit(), Error);
  EXPECT_THROW((void)detached.commit(), Error);
  auto plan = api.call("stdlib.specialize", requirements);
  ASSERT_EQ(plan.at("status"), Value("compatible"));
  auto &selected = plan.at("steps").array().front();
  auto id = NodeID::parse(selected.at("subject").string());
  EXPECT_FALSE(pinned.find(id));
  ASSERT_EQ(selected.at("checks").at("contract").at("theorem"),
            proposal.at("proof").at("artifact"));
  auto entry = NodeID::parse(plan.at("entry").string());
  auto contractID =
      NodeID::parse(selected.at("checks").at("contract").at("obligation").string());
  apply(plan);
  EXPECT_TRUE(api.call("stdlib.specialize", requirements).at("changes").array().empty());
  auto other = requirements;
  other["bindings"] = Object{{"T", "u8"}};
  auto another = api.call("stdlib.find", other);
  auto &derived = another.at("items").array().front().at("checks").at("contract");
  EXPECT_NE(derived.at("obligation"), Value(contractID.str()));
  EXPECT_NE(derived.at("key"), selected.at("checks").at("contract").at("key"));
  EXPECT_EQ(derived.at("theorem"), proposal.at("proof").at("artifact"));
  EXPECT_EQ(another.at("stats").at("solver_checks"), Value(0));
  EXPECT_EQ(another.at("stats").at("queries").at("generic_theorem").at("reused"), Value(1));

  // A portable component must retain the declaration AND the original theorem.
  auto portable = store.begin();
  Module exports;
  auto module = NodeID::named("instance export module");
  exports.exports.emplace("copy", Export{entry, readSignature(store.head(), entry)});
  portable.put(exports.node(module));
  auto component = moduleSnapshot(portable.preview(), module);
  EXPECT_EQ(componentRoot(component), module);
  ASSERT_TRUE(component.find(family));
  ASSERT_TRUE(component.find(law));
  Engine fresh(store, component, CacheMode::Disabled);
  registerVerification(fresh, Target::native(), runner);
  EXPECT_TRUE(verify(fresh).ok());
  EXPECT_GT(fresh.stats("generic_theorem").executions, 0u);
  EXPECT_EQ(fresh.stats("generic_theorem").reused, 0u);

  auto tamper = [&](Node node) {
    auto updated = store.begin();
    updated.put(node);
    stale(updated.preview(), entry);
  };
  // Each edit leaves a well-typed graph. None can inherit this theorem.
  tamper(makeFunction(id, {{Type::Bool}, Type::Bool}, Array{"not", x}));
  tamper(makeFunction(subject, unary, Array{"add", x, 0}));
  auto declaration = store.head().at(family).payload.object();
  declaration["version"] = 2;
  tamper(library::record(family, declaration));
  auto manifest = plan.at("resolution");
  auto fields = manifest.at("manifest").object();
  auto steps = fields.at("steps").array();
  auto first = steps.at(0).object();
  first["evidence"] = Array{};
  fields["steps"] = Array{first};
  tamper(library::record(NodeID::parse(manifest.at("id").string()), fields));
  auto changed = store.begin();
  changed.put(makeTest(fixture, subject, {7}, 7));
  Engine warm(store, changed.preview());
  registerVerification(warm, Target::native(), runner);
  EXPECT_TRUE(verifyTarget(warm, entry).ok());
  EXPECT_EQ(warm.stats("generic_theorem").executions, 0u);
  EXPECT_EQ(warm.events("solver_check"), 0u);
}

TEST_F(SemanticLibrary, GenericReviewIdentifiesTheFailedRepresentativeContract) {
  Object data{{"request",
               Object{{"id", members.back().id.str()}, {"declaration", identityFamily()}}}};
  auto proposal = api.call("stdlib.generalize", data);
  ASSERT_TRUE(proposal.at("accepted").boolean());
  auto family = NodeID::parse(proposal.at("generic").string());
  auto tx = api.call("graph.begin").at("tx");
  api.call("graph.batch", Object{{"tx", tx}, {"changes", proposal.at("changes")}});
  ASSERT_TRUE(api.call("graph.commit", Object{{"tx", tx}}).at("ok").boolean());

  Engine initial(store, store.head());
  registerVerification(initial, Target::native(), runner);
  ASSERT_EQ(decode(initial.run("generic_theorem", family).bytes).at("status"),
            Value("proven"));
  auto check = [&](bool pre, bool post, std::string_view expected) {
    auto changed = store.begin();
    changed.put(makeContract(law, subject, pre, post));
    for (auto mode : {CacheMode::Persistent, CacheMode::Disabled}) {
      Engine engine(store, changed.preview(), mode);
      registerVerification(engine, Target::native(), runner);
      try {
        (void)engine.run("generic_theorem", family);
        FAIL() << "changed representative inherited the original proof";
      } catch (const Error &error) {
        EXPECT_EQ(error.code, "unsupported");
        EXPECT_EQ(error.node, law.str());
        EXPECT_NE(std::string_view(error.what()).find(expected), std::string_view::npos)
            << error.what();
      }
    }
  };
  check(true, false, "disproven");
  check(false, true, "unsupported (empty precondition domain)");
}

TEST_F(SemanticLibrary, ArithmeticOnElementsCannotBecomeAnEmbeddingProof) {
  Object data{{"request",
               Object{{"id", members.back().id.str()}, {"declaration", identityFamily()}}}};
  auto before = store.head();
  Session reader(store, {.runner = runner});
  auto allowed = reader.call("stdlib.generalize", data);
  ASSERT_TRUE(allowed.at("accepted").boolean());
  EXPECT_FALSE(allowed.at("authorized").boolean());
  auto tx = reader.call("graph.begin").at("tx");
  EXPECT_THROW((void)reader.call("graph.batch",
                                 Object{{"tx", tx}, {"changes", allowed.at("changes")}}),
               Error);
  EXPECT_EQ(before.digest(), store.head().digest());
  // All these bodies are provably the identity on the carrier. None
  // justifies replacing the carrier with an arbitrary copyable type.
  for (auto body : Array{Array{"add", x, 0}, Array{"if", Array{"le", x, x}, x, x},
                         Array{"if", Array{"eq", x, 0}, 0, x}}) {
    auto updated = store.begin();
    updated.put(makeFunction(subject, unary, body));
    auto snapshot = updated.commit();
    Engine check(store, snapshot);
    registerVerification(check, Target::native(), runner);
    ASSERT_EQ(checkObligation(check, law).status, Status::Proven);
    auto denied = api.call("stdlib.generalize", data);
    EXPECT_FALSE(denied.at("accepted").boolean());
    EXPECT_TRUE(denied.at("changes").array().empty());
    EXPECT_EQ(denied.at("obligations").array()[0].at("code"),
              Value("unestablished_parameterization"));
  }
}

TEST_F(SemanticLibrary, SizeRestrictionCannotMakeTheDomainVacuous) {
  auto owner = NodeID::named("vector representative"), test = NodeID::named("vector sample");
  auto claim = NodeID::named("vector length claim");
  Signature sig{{Type::vector(Type::I64, 4)}, Type::I64};
  Value pre = Array{"ge", Array{"length", x}, 3};
  auto theorem = makeContract(claim, owner, pre, Array{"eq", out, 0});
  auto bindings = library::bindings(
      owner, sig,
      Object{{"key", "example.window"}, {"description", "Require at least three."}},
      std::array{test}, &theorem);
  auto family = library::generic(
      bindings.back(), claim,
      Object{
          {"version", 1},
          {"interface", Object{{"params", Array{Object{{"array", "$T"}, {"length", "$N"}}}},
                               {"result", "i64"}}},
          {"parameters", Object{{"T", Object{{"requires", "copy"}}},
                                {"N", Object{{"min", 1}, {"max", 4}}}}},
          {"example", Object{{"args", Array{0}}, {"expected", 0}}}});
  auto tx = store.begin();
  tx.put(makeFunction(owner, sig, 0));
  tx.put(theorem);
  tx.put(makeTest(test, owner, {Array{0, 0, 0}}, 0));
  for (auto &node : bindings)
    tx.put(node);
  tx.put(family);
  (void)tx.commit();
  for (auto mode : {CacheMode::Persistent, CacheMode::Persistent, CacheMode::Disabled}) {
    Session request(store, {.runner = runner, .cache = mode});
    for (int n : {1, 3}) {
      auto answer = request.call("stdlib.select_implementation",
                                 Object{{"generic", family.id.str()},
                                        {"bindings", Object{{"T", "u8"}, {"N", n}}},
                                        {"requires", pre},
                                        {"evidence", Array{"formal_proof"}}});
      if (n == 3)
        ASSERT_FALSE(answer.at("selected").isNull());
      else {
        ASSERT_TRUE(answer.at("selected").isNull());
        auto &reason = answer.at("excluded").array().at(0);
        ASSERT_EQ(reason.at("status"), Value("unknown"));
        EXPECT_EQ(reason.at("reasons").array()[0].at("code"), Value("contract_not_proven"));
      }
    }
  }
}

TEST_F(SemanticLibrary, BoundPinsAndTheWholeWrapperBudgetAreRecheckedOnReplay) {
  auto selected = plan();
  auto root = NodeID::parse(selected.at("entry").string());
  auto manifest = NodeID::parse(selected.at("resolution").at("id").string());
  auto data = store.head().at(manifest).payload.object();
  ASSERT_EQ(data.at("format"), Value(library::Bounded));
  EXPECT_EQ(data.at("bounds"), selected.at("resource_evidence"));
  EXPECT_EQ(selected.at("resources").at("execution_steps").at("upper"), Value(3));
  auto invalid = [&](Object payload) {
    auto tx = store.begin();
    tx.put(library::record(manifest, payload));
    stale(tx.preview(), root);
  };
  for (auto key : {"key", "artifact"}) {
    auto forged = data;
    auto pin = forged.at("bounds").object();
    pin[key] = hash("bogus", "resource").hex();
    forged["bounds"] = pin;
    invalid(forged);
  }
  auto tooSmall = data;
  auto request = data.at("request").object();
  // The chosen identity takes a single step. The wrapper also evaluates
  // its argument and performs the call.
  request["constraints"] = Object{{"execution_steps", 1}};
  tooSmall["request"] = request;
  invalid(tooSmall);
  auto old = data;
  old.erase("bounds");
  old["format"] = library::Resolution;
  invalid(old);
}
} // namespace
} // namespace graphc::test
