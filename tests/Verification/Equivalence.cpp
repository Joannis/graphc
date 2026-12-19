#include "graphc/Verification/Equivalence.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("compare.left"), G = NodeID::named("compare.right"),
           H = NodeID::named("compare.helper"), K = NodeID::named("compare.constant"),
           A = NodeID::named("compare.first"), B = NodeID::named("compare.second");
const Value x = Array{"arg", 0}, r = Array{"result"}, local = Array{"local", 0},
            call = Array{"call", H.str(), x};
const Signature unary{{Type::I64}, Type::I64};

EquivalenceResult compare(Value left, Value right, Signature sig = unary, Value pre = true,
                          SolverOptions options = {}) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, sig, std::move(left)));
  tx.put(makeFunction(G, sig, std::move(right)));
  EquivalenceChecker check(store, tx.preview(), tx.preview(), {.solver = options});
  auto result = check.compare(F, G, pre);
  auto stats = check.statistics();
  EXPECT_EQ(stats.at("test_executions"), Value(0));
  EXPECT_EQ(stats.at("jit_links"), Value(0));
  EXPECT_EQ(stats.at("compilation_executions"), Value(0));
  return result;
}

TEST(Equivalence, ComparesTypedValuesAndRequiresTotalNonemptyDomains) {
  Value plus = Array{"add", x, 1};
  EXPECT_TRUE(compare(plus, Array{"sub", x, -1}).proven());
  Value grows = Array{"gt", plus, x};
  Signature predicate{{Type::I64}, Type::Bool};
  auto wrong = compare(grows, true, predicate);
  ASSERT_EQ(wrong.status, Status::Disproven);
  auto &example = wrong.details.at("counterexample");
  EXPECT_EQ(example.at("args"), Value(Array{INT64_MAX}));
  EXPECT_EQ(example.at("left").at("result"), Value(false));
  EXPECT_EQ(example.at("right").at("result"), Value(true));
  EXPECT_TRUE(example.at("canonical").boolean());
  EXPECT_TRUE(wrong.reusable);
  EXPECT_TRUE(compare(grows, true, predicate, Array{"lt", x, INT64_MAX}).proven());
  EXPECT_EQ(compare(x, x, unary, false).status, Status::Unsupported);
  auto partial = compare(x, x, unary, Array{"eq", Array{"div", 0, x}, 0});
  EXPECT_EQ(partial.status, Status::Unsupported);
  EXPECT_EQ(partial.details.at("invalid_input").at("args"), Value(Array{0}));
  EXPECT_FALSE(partial.reusable);
  EXPECT_THROW(compare(x, x, unary, Array{"result"}), Error);
  EXPECT_THROW(compare(x, x, unary, Array{"eq", Array{"proof_index"}, 0}), Error);
}

TEST(Equivalence, CheckedSignedProductRetainsFaultsAndExactInterval) {
  Signature predicate{{Type::I64}, Type::Bool};
  for (int64_t factor : std::array<int64_t, 4>{1, 2, 1000000000, INT64_MAX}) {
    Value product = Array{"mul", x, factor};
    Value fits =
        Array{"and", Array{"ge", x, INT64_MIN / factor}, Array{"le", x, INT64_MAX / factor}};
    Value checked = Array{"eq", Array{"div", product, x}, factor};
    EXPECT_TRUE(
        compare(Array{"if", Array{"eq", x, 0}, true, checked}, fits, predicate).proven());
    EXPECT_EQ(compare(checked, fits, predicate, Array{"eq", x, 0}).status, Status::Disproven);
  }
  // Wrong factors, different divisors and negative factors keep division.
  auto check = [&](Value factor, Value divisor, Value expected, bool result) {
    auto test = Array{"eq", Array{"div", Array{"mul", x, factor}, divisor}, expected};
    EXPECT_TRUE(compare(test, result, predicate, Array{"eq", x, 4}).proven());
  };
  check(2, x, 3, false);
  check(2, 1, 2, false);
  check(-1, x, -1, true);
}

TEST(Equivalence, NestedMutationsRequireEqualValuesGuardsAndStorageOperations) {
  const auto table = Type::map(Type::string(), Type::vector(Type::I64));
  Signature sig{
      {Type::mut(table), Type::view(Type::string()), Type::I64}, Type::I64, {.memory = true}};
  Value index = Array{"arg", 1}, value = Array{"arg", 2};
  auto append = [&](Value item, const char *op = "push") -> Value {
    return Array{"mut", Array{"get", x, index}, Array{op, local, item}};
  };
  auto base = append(Array{"add", value, value});
  auto doubled = append(Array{"mul", value, 2});
  auto proof = compare(base, doubled, sig);
  ASSERT_TRUE(proof.proven());
  EXPECT_EQ(proof.details.at("mode"), "storage_congruence");
  EXPECT_EQ(proof.details.at("scalar_checks"), 1);
  EXPECT_EQ(compare(base, append(value), sig).status, Status::Unsupported);
  EXPECT_EQ(compare(base, append(value, "reserve"), sig).status, Status::Unsupported);
  EXPECT_EQ(compare(base, doubled, sig, Array{"ge", value, 0}).status, Status::Unsupported);
  auto guarded = append(Array{"assert", Array{"ne", value, 0}, value});
  EXPECT_EQ(compare(append(value), guarded, sig).status, Status::Unsupported);
}

TEST(Equivalence, StorageProofTracksTransitiveChangesAcrossWarmAndFreshChecks) {
  Store store(":memory:");
  auto tx = store.begin();
  auto v = Type::vector(Type::I64);
  Signature sig{{Type::mut(v), Type::I64}, Type::I64, {.memory = true}};
  Value arg = Array{"arg", 1};
  tx.put(makeFunction(F, sig, Array{"call", G.str(), x, arg}));
  tx.put(makeFunction(G, sig, Array{"push", x, Array{"call", H.str(), arg}}));
  tx.put(makeFunction(H, unary, Array{"add", x, 1}));
  auto original = tx.commit();
  auto check = [&](Value replacement, Status expected) {
    auto edit = store.begin();
    edit.put(makeFunction(H, unary, std::move(replacement)));
    auto current = edit.commit();
    EquivalenceChecker cold(store, original, current);
    auto proof = cold.compare(F, F);
    ASSERT_EQ(proof.status, expected);
    EXPECT_EQ(proof.reusable, expected == Status::Proven);
    EXPECT_EQ(cold.statistics().at("solver_checks"), 1);
    EquivalenceChecker warm(store, original, current);
    EXPECT_EQ(warm.compare(F, F).value(), proof.value());
    EXPECT_EQ(warm.statistics().at("solver_checks"), 0);
    EquivalenceChecker fresh(store, original, current, {.cache = CacheMode::Disabled});
    EXPECT_EQ(fresh.compare(F, F).value(), proof.value());
    EXPECT_EQ(fresh.statistics().at("solver_checks"), 1);
  };
  check(Array{"sub", x, -1}, Status::Proven);
  check(Array{"sub", x, 1}, Status::Unsupported);
}

TEST(Equivalence, CanonicalCompositeAndNumericFrames) {
  auto text = Type::string(5);
  Value length = Array{"length", x};
  EXPECT_TRUE(compare(x, Array{"slice", x, 0, length}, {{text}, text}).proven());
  auto vector = Type::vector(Type::U8, 3);
  EXPECT_TRUE(compare(x, Array{"slice", x, 0, length}, {{vector}, vector}).proven());
  auto record = Type::record({{"valid", Type::Bool}, {"items", vector}});
  auto identity = Array{"with", x, "items", Array{"field", x, "items"}};
  EXPECT_TRUE(compare(identity, x, {{record}, record}).proven());
  Value cast = Array{"cast", "i8", Array{"cast", "u8", x}};
  EXPECT_TRUE(compare(cast, x, {{Type::I8}, Type::I8}).proven());
  EXPECT_TRUE(
      compare(Array{"add", x, Array{"literal", "f32", 0.0}}, x, {{Type::F32}, Type::F32})
          .proven());
  auto wrong =
      compare(Array{"div", x, x}, 1.0, {{Type::F64}, Type::F64}, Array{"eq", x, 0.0});
  ASSERT_EQ(wrong.status, Status::Disproven);
  EXPECT_EQ(wrong.details.at("counterexample").at("left").at("guard"), Value("division"));
}

TEST(Equivalence, FirstGuardAndStrictCallOperandsReplayInWorker) {
  Store store(":memory:");
  auto tx = store.begin();
  Value divides = Array{"div", 0, x};
  Value fails = Array{"assert", false, 1};
  tx.put(makeFunction(H, unary, Array{"let", divides, fails}));
  tx.put(makeFunction(F, unary, call));
  tx.put(makeFunction(G, unary, Array{"let", fails, divides}));
  auto snapshot = tx.commit();
  EquivalenceChecker checker(store, snapshot, snapshot);
  auto mismatch = checker.compare(F, G);
  ASSERT_EQ(mismatch.status, Status::Disproven);
  auto example = mismatch.details.at("counterexample");
  EXPECT_EQ(example.at("reason"), Value("guard"));
  EXPECT_EQ(example.at("left").at("node"), H.str());
  EXPECT_EQ(example.at("left").at("location").at("path"), Value("/1"));
  auto ids = expressionIDs(snapshot.at(H));
  EXPECT_EQ(example.at("left").at("expression_id"), Value(ids.at("/1").str()));
  EXPECT_EQ(example.at("left").at("revision"), Value(snapshot.at(H).revision.hex()));
  EXPECT_EQ(example.at("right").at("guard"), Value("assertion"));
  Engine native(store, snapshot);
  registerCompiler(native, Target::native());
  for (auto id : {F, G}) {
    try {
      runner.execute(native, id, example.at("args").array());
      FAIL() << "expected a guard";
    } catch (const GuardFailure &error) {
      auto &side = example.at(id == F ? "left" : "right");
      EXPECT_EQ(side.at("guard"), Value(error.code));
      EXPECT_EQ(side.at("node"), Value(error.node));
      EXPECT_EQ(side.at("site"), Value(error.site));
    }
  }
  EXPECT_TRUE(checker.compare(F, G, Array{"ne", x, 0}).proven());
  auto edit = store.begin();
  // A reused proof must point to the current occurrence, even in a callee.
  ids.at("/1") = NodeID::named("compare.rebound.division");
  edit.putExact(withExpressionIDs(snapshot.at(H), ids));
  auto rebound = edit.preview();
  EquivalenceChecker warm(store, rebound, snapshot);
  auto updated = warm.compare(F, G);
  EXPECT_EQ(updated.key, mismatch.key);
  EXPECT_EQ(warm.statistics().at("solver_checks"), Value(0));
  EXPECT_EQ(updated.details.at("counterexample").at("left").at("expression_id"),
            Value(ids.at("/1").str()));
  EquivalenceChecker fresh(store, rebound, snapshot, {.cache = CacheMode::Disabled});
  EXPECT_EQ(fresh.compare(F, G).value(), updated.value());

  edit.put(makeFunction(H, unary, 0));
  edit.put(makeFunction(F, unary, Array{"call", H.str(), divides}));
  edit.put(makeFunction(G, unary, 0));
  EquivalenceChecker argument(store, edit.preview(), edit.preview());
  auto lost = argument.compare(F, G);
  EXPECT_EQ(lost.status, Status::Disproven);
  EXPECT_EQ(lost.details.at("counterexample").at("left").at("guard"), Value("division"));
  EXPECT_TRUE(compare(Array{"let", 0, fails}, fails).proven());
}

TEST(Equivalence, SymbolicInputAndObservableOutputReplayInWorker) {
  Store store(":memory:");
  auto tx = store.begin();
  const Signature sig{{}, Type::I64, {true, true}};
  Value first = Array{"byte", 0}, read = Array{"emit", first};
  Value prefix = Array{"emit", 65};
  auto write = [&](Value item) {
    return Array{"let", prefix, Array{"let", std::move(item), 0}};
  };
  tx.put(makeFunction(H, sig, read));
  tx.put(makeFunction(F, sig, write(Array{"call", H.str()})));
  tx.put(makeFunction(G, sig, write(Array{"emit", Array{"bit_xor", first, 1}})));
  auto snapshot = tx.commit();
  EquivalenceChecker checker(store, snapshot, snapshot);
  auto mismatch = checker.compare(F, G);
  ASSERT_EQ(mismatch.status, Status::Disproven);
  auto example = mismatch.details.at("counterexample");
  EXPECT_EQ(example.at("reason"), Value("output_byte"));
  EXPECT_EQ(example.at("offset"), Value(1));
  EXPECT_EQ(example.at("left_byte"), Value(0));
  EXPECT_EQ(example.at("right_byte"), Value(1));
  EXPECT_EQ(example.at("input_length"), Value(1));
  auto input = Input::parse(example.at("input"));
  Engine native(store, snapshot);
  registerCompiler(native, Target::native());
  for (auto id : {F, G}) {
    std::string bytes;
    const auto &side = example.at(id == F ? "left" : "right");
    EXPECT_EQ(runner.execute(native, id, {}, nullptr, &input, &bytes), side.at("result"));
    EXPECT_EQ(Output(bytes).value(), side.at("output"));
  }
  EXPECT_TRUE(compare(write(read), write(Array{"let", first, read}), sig).proven());
  auto shorter = compare(write(read), Array{"let", read, 0}, sig);
  EXPECT_EQ(shorter.details.at("counterexample").at("reason"), Value("output_length"));
  Value fail = Array{"assert", false, 1};
  EXPECT_TRUE(compare(Array{"let", prefix, fail}, fail, sig).proven());
}

TEST(Equivalence, RecursiveExternalAndResourceLimitedProgramsFailClosed) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, Array{"call", F.str(), x}));
  tx.put(makeFunction(G, unary, x));
  auto external = unary;
  external.capabilities.emplace("device.sample", CallInterface{{Type::I64}, Type::I64});
  tx.put(makeFunction(H, external, Array{"external", "device.sample", x}));
  EquivalenceChecker checker(store, tx.preview(), tx.preview());
  EXPECT_EQ(checker.compare(F, F).status, Status::Unsupported);
  EXPECT_EQ(checker.compare(H, H).status, Status::Unsupported);
  EXPECT_EQ(checker.statistics().at("external_calls"), Value(0));
  EXPECT_EQ(checker.statistics().at("solver_checks"), Value(0));
  tx.put(makeFunction(F, {{Type::I64}, Type::I64, {true}}, x));
  EquivalenceChecker effects(store, tx.preview(), tx.preview());
  EXPECT_EQ(effects.compare(F, G).status, Status::Unsupported);
  auto inconclusive = compare(Array{"mul", x, x}, 10, unary, true, {1000, 1});
  EXPECT_TRUE(inconclusive.status == Status::Unknown ||
              inconclusive.status == Status::Timeout);
  EXPECT_FALSE(inconclusive.reusable);
}

TEST(Equivalence, BothTransitiveClosuresAndTheDomainParticipateInReuse) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeConstant(K, Type::I64, 1));
  tx.put(makeFunction(H, unary, Array{"add", x, Array{"const", K.str()}}));
  tx.put(makeFunction(F, unary, call));
  auto base = tx.commit();
  auto run = [&](const Snapshot &left, const Snapshot &right, CacheMode mode, bool warm,
                 const Value &domain = true) {
    EquivalenceChecker check(store, left, right, {.cache = mode});
    auto result = check.compare(F, F, domain);
    auto stats = check.statistics(true);
    auto &query = stats.at("queries").at("equivalence");
    EXPECT_EQ(query.at("executed").integer() == 0, warm);
    if (warm) {
      EXPECT_GE(query.at("reused").integer(), 1);
    }
    EXPECT_EQ(stats.at("solver_checks").integer() == 0, warm);
    return result;
  };
  auto edit = store.begin();
  edit.put(makeFunction(H, unary, Array{"sub", x, -1}));
  auto other = edit.preview();
  auto proof = run(base, other, CacheMode::Persistent, false);
  ASSERT_TRUE(proof.proven());
  EXPECT_EQ(proof.details.at("left_depth"), Value(2));
  edit.put(makeFunction(G, unary, 97));
  auto unrelated = edit.preview();
  EXPECT_EQ(run(base, unrelated, CacheMode::Persistent, true).value(), proof.value());
  EXPECT_EQ(run(base, unrelated, CacheMode::Disabled, false).value(), proof.value());
  auto change = store.begin();
  change.put(makeConstant(K, Type::I64, 0));
  auto zero = change.preview();
  auto refutation = run(zero, other, CacheMode::Persistent, false);
  EXPECT_EQ(refutation.status, Status::Disproven);
  EXPECT_NE(refutation.key, proof.key);
  EXPECT_EQ(run(zero, other, CacheMode::Persistent, true).value(), refutation.value());
  EXPECT_EQ(run(zero, other, CacheMode::Disabled, false).value(), refutation.value());
  auto reverse = run(other, zero, CacheMode::Persistent, false);
  EXPECT_NE(reverse.key, refutation.key);
  EXPECT_EQ(reverse.details.at("counterexample").at("left").at("result"), Value(1));
  EXPECT_EQ(reverse.details.at("counterexample").at("right").at("result"), Value(0));
  auto restricted = run(other, zero, CacheMode::Persistent, false, Array{"eq", x, 42});
  EXPECT_NE(reverse.key, restricted.key);
  EXPECT_EQ(restricted.details.at("counterexample").at("args"), Value(Array{42}));
  EXPECT_EQ(run(other, base, CacheMode::Persistent, false).status, Status::Proven);
}

TEST(Equivalence, ResolvedSignednessInvalidatesAnUneditedCallPath) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeType(K, Type::I8));
  tx.put(makeFunction(H, unary, Array{"cast", "i64", Array{"cast", typeRef(K), x}}));
  tx.put(makeFunction(F, unary, call));
  auto base = tx.commit();
  EquivalenceChecker same(store, base, base);
  auto identity = same.compare(F, F);
  ASSERT_TRUE(identity.proven());
  auto edit = store.begin();
  edit.put(makeType(K, Type::U8));
  auto changed = edit.preview();
  for (auto id : {F, H})
    EXPECT_EQ(base.at(id).revision, changed.at(id).revision);
  EquivalenceChecker check(store, base, changed);
  auto result = check.compare(F, F);
  ASSERT_EQ(result.status, Status::Disproven);
  EXPECT_NE(result.key, identity.key);
  const auto &example = result.details.at("counterexample");
  EXPECT_EQ(example.at("args"), Value(Array{128}));
  EXPECT_EQ(example.at("left").at("result"), Value(-128));
  EXPECT_EQ(example.at("right").at("result"), Value(128));
  EquivalenceChecker warm(store, base, changed);
  EquivalenceChecker fresh(store, base, changed, {.cache = CacheMode::Disabled});
  EXPECT_EQ(warm.compare(F, F).value(), result.value());
  EXPECT_EQ(warm.statistics().at("solver_checks"), Value(0));
  EXPECT_EQ(fresh.compare(F, F).value(), result.value());
}

TEST(Equivalence, StaticDepthAndExpansionLimitsPrecedeAnyProof) {
  Store store(":memory:");
  auto tx = store.begin();
  auto chain = [](int i) { return NodeID::named("comparison.chain." + std::to_string(i)); };
  tx.put(makeFunction(chain(0), unary, x));
  for (int i = 1; i <= MaxCallDepth; ++i)
    tx.put(makeFunction(chain(i), unary, Array{"call", chain(i - 1).str(), x}));
  tx.put(makeFunction(G, unary, x));
  auto base = tx.commit();
  EquivalenceChecker check(store, base, base);
  NodeID tail = chain(MaxCallDepth - 1), overflow = chain(MaxCallDepth);
  EXPECT_TRUE(check.compare(tail, tail).proven());
  // Previously visited children still consume frames. Even an identical
  // program cannot bypass the full static depth check.
  EXPECT_EQ(check.compare(overflow, overflow).status, Status::Unsupported);
  auto deep = check.compare(tail, G);
  EXPECT_EQ(deep.status, Status::Unsupported);
  EXPECT_FALSE(deep.reusable);
  EXPECT_EQ(check.statistics().at("solver_checks"), Value(0));
  Value fold = Array{"fold", 64, 64, 0, Array{"add", local, 1}};
  Value nested = Array{"fold", 64, 64, 0, Array{"fold", 64, 64, 0, fold}};
  auto excessive = compare(nested, x);
  EXPECT_EQ(excessive.status, Status::Unsupported);
  EXPECT_EQ(excessive.details.at("reason"), "expanded formula exceeds 65536 slots");
  EXPECT_FALSE(excessive.reusable);
}

TEST(Equivalence, NestedExpansionCountsInitializersOnceAndSkipsZeroLimitSteps) {
  Value step = Array{"fold", 3, 3, local, Array{"add", local, 1}};
  Value bounded = Array{"fold", 2, 2, x, step};
  EXPECT_TRUE(compare(bounded, Array{"add", x, 6}).proven());

  Value huge = local;
  for (int i = 0; i < 12; ++i)
    huge = Array{"fold", 64, 64, 0, std::move(huge)};
  Value skipped = Array{"fold", 0, 0, step, huge};
  Value outer = Array{"fold", 2, 2, x, skipped};
  EXPECT_TRUE(compare(outer, Array{"add", x, 6}).proven());
  EXPECT_EQ(compare(outer, x).status, Status::Disproven);
}

TEST(Equivalence, UnrollingAcceptsTheLastAvailableSlot) {
  auto wide = Type::array(Type::I64, 62);
  Signature sig{{wide}, wide};
  auto unroll = [&](Value count) {
    Value inner = Array{"fold", 15, 15, local, local};
    return compare(Array{"fold", 62, std::move(count), x, inner}, x, sig);
  };
  // Two slots for the count, then 62-wide results and initializers.
  // 2 + 124 + 62 * (1 + 124 + 15 * 62) = 65,536.
  EXPECT_TRUE(unroll(Array{"cast", "i64", 62}).proven());
  auto extra = unroll(Array{"add", 62, 0});
  EXPECT_EQ(extra.status, Status::Unsupported);
  EXPECT_EQ(extra.details.at("reason"), "expanded formula exceeds 65536 slots");
}

TEST(Equivalence, ReusesOnlyPositiveContextIndependentProofsThroughLargeLoops) {
  Store store(":memory:");
  auto tx = store.begin();
  auto fold = Array{"fold", MaxIterations, x, 0, Array{"call", H.str(), local}};
  tx.put(makeFunction(H, unary, Array{"add", x, 1}));
  tx.put(makeFunction(F, unary, fold));
  tx.put(makeFunction(G, unary, Array{"let", call, 0}));
  auto base = tx.commit();
  auto edit = store.begin();
  edit.put(makeFunction(H, unary, Array{"sub", x, -1}));
  auto rewritten = edit.preview();
  EquivalenceChecker check(store, base, rewritten);
  auto lifted = check.compare(F, F);
  ASSERT_TRUE(lifted.proven());
  EXPECT_EQ(lifted.details.at("mode"), Value("congruence"));
  EXPECT_EQ(lifted.details.at("premises"), Value(Array{H.str()}));
  EXPECT_TRUE(check.compare(G, G).proven());
  EXPECT_TRUE(check.compare(H, H).proven());
  EXPECT_EQ(check.statistics().at("solver_checks"), Value(1));
  EquivalenceChecker warm(store, base, rewritten);
  EXPECT_EQ(warm.compare(F, F).value(), lifted.value());
  EXPECT_EQ(warm.statistics().at("solver_checks"), Value(0));
  EquivalenceChecker same(store, base, base);
  EXPECT_EQ(same.compare(F, F).details.at("mode"), Value("identity"));
  EXPECT_EQ(same.statistics().at("solver_checks"), Value(0));

  edit.put(makeFunction(H, unary, x));
  EquivalenceChecker broken(store, base, edit.preview());
  EXPECT_EQ(broken.compare(F, F).status, Status::Unsupported);
  auto ignored = broken.compare(G, G);
  EXPECT_TRUE(ignored.proven());
  EXPECT_EQ(ignored.details.at("mode"), Value("exact"));
  EXPECT_EQ(broken.compare(H, H).status, Status::Disproven);

  Signature writer{{Type::I64}, Type::I64, {false, true}};
  edit.put(makeFunction(F, writer, fold));
  Value fail = Array{"assert", false, 1};
  edit.put(makeFunction(H, writer, fail));
  auto before = edit.preview();
  edit.put(makeFunction(H, writer, Array{"let", Array{"emit", 1}, fail}));
  EquivalenceChecker prefix(store, before, edit.preview());
  EXPECT_TRUE(prefix.compare(H, H).proven());
  EXPECT_EQ(prefix.compare(F, F).status, Status::Unsupported);
}

TEST(Equivalence, RewritesAroundSharedLoopsMustPreserveValuesAndFirstFailure) {
  Store store(":memory:");
  auto tx = store.begin();
  Value fold =
      Array{"fold", MaxIterations, x, 0, Array{"add", local, Array{"const", K.str()}}};
  tx.put(makeConstant(K, Type::I64, 1));
  tx.put(makeFunction(H, unary, fold));
  tx.put(makeFunction(F, unary, Array{"add", call, 1}));
  Value again = Array{"call", H.str(), Array{"sub", Array{"add", x, 1}, 1}};
  tx.put(makeFunction(G, unary, Array{"sub", again, -1}));
  tx.put(makeFunction(A, unary, 1));
  auto base = tx.commit();
  EquivalenceChecker check(store, base, base);
  auto proof = check.compare(F, G);
  ASSERT_TRUE(proof.proven());
  EXPECT_EQ(proof.details.at("mode"), Value("shared_calls"));
  EXPECT_EQ(proof.details.at("callees"), Value(Array{H.str()}));
  EXPECT_TRUE(proof.reusable);
  EquivalenceChecker warm(store, base, base);
  EXPECT_EQ(warm.compare(F, G).value(), proof.value());
  EXPECT_EQ(warm.statistics().at("solver_checks"), Value(0));
  EquivalenceChecker fresh(store, base, base, {.cache = CacheMode::Disabled});
  EXPECT_EQ(fresh.compare(F, G).value(), proof.value());
  // The earlier proof loaded H on both sides. A one-sided use of H still
  // needs expansion or an explicit guarantee in these new comparisons.
  for (auto [left, right] : {std::pair{F, A}, std::pair{A, G}}) {
    auto answer = check.compare(left, right);
    EXPECT_EQ(answer.status, Status::Unsupported);
    EquivalenceChecker isolated(store, base, base, {.cache = CacheMode::Disabled});
    EXPECT_EQ(isolated.compare(left, right).value(), answer.value());
  }

  // The helper's own revision stays fixed, but its typed closure changed.
  auto edit = store.begin();
  edit.put(makeConstant(K, Type::I64, 2));
  auto other = edit.preview();
  EquivalenceChecker changed(store, base, other);
  auto rejected = changed.compare(F, G);
  EXPECT_EQ(rejected.status, Status::Unsupported);
  EXPECT_NE(rejected.key, proof.key);
  EquivalenceChecker uncached(store, base, other, {.cache = CacheMode::Disabled});
  EXPECT_EQ(uncached.compare(F, G).value(), rejected.value());
  edit.put(makeConstant(K, Type::I64, 1));
  auto separate = Array{"call", H.str(), 0};
  auto inconclusive = [&](Value a, Value b) {
    edit.put(makeFunction(F, unary, std::move(a)));
    edit.put(makeFunction(G, unary, std::move(b)));
    EquivalenceChecker comparison(store, edit.preview(), edit.preview());
    auto answer = comparison.compare(F, G);
    EXPECT_EQ(answer.status, Status::Unknown);
    EXPECT_FALSE(answer.reusable);
    EXPECT_FALSE(answer.details.contains("counterexample"));
  };
  inconclusive(call, separate);
  inconclusive(Array{"let", call, 0}, Array{"let", separate, 0});
  Value fails = Array{"assert", false, 1};
  inconclusive(Array{"let", call, fails}, Array{"let", fails, call});
  inconclusive(Array{"let", call, separate}, Array{"let", separate, call});
  EquivalenceChecker restricted(store, edit.preview(), edit.preview());
  EXPECT_TRUE(restricted.compare(F, G, Array{"eq", x, 0}).proven());
}

TEST(Equivalence, SharedCallsSupportInputAndExcludeWriters) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature reader{{}, Type::Bool, {true}};
  Value length = Array{"input_length"};
  Value body = Array{"fold", MaxIterations, length, false, Array{"not", local}};
  tx.put(makeFunction(H, reader, body));
  Value read = Array{"call", H.str()};
  tx.put(makeFunction(F, reader, Array{"not", read}));
  tx.put(makeFunction(G, reader, Array{"eq", read, false}));
  EquivalenceChecker readers(store, tx.preview(), tx.preview());
  EXPECT_TRUE(readers.compare(F, G).proven());
  Signature writer{{}, Type::I64, {true, true}};
  Value output = Array{"fold", MaxIterations, length, 0,
                       Array{"emit", Array{"byte", Array{"local", 1}}}};
  tx.put(makeFunction(H, writer, output));
  tx.put(makeFunction(F, writer, Array{"let", read, read}));
  tx.put(makeFunction(G, writer, read));
  EquivalenceChecker writers(store, tx.preview(), tx.preview());
  EXPECT_EQ(writers.compare(F, G).status, Status::Unsupported);
}

TEST(Equivalence, InductiveContractSummarizesALargeHelperOnlyOnItsDomain) {
  Store store(":memory:");
  auto tx = store.begin();
  Value fold = Array{"fold", MaxIterations, x, 0, Array{"add", local, 1}};
  Value domain = Array{"and", Array{"ge", x, 0}, Array{"le", x, MaxIterations}};
  Value invariant = Array{"eq", local, Array{"local", 1}};
  tx.put(makeFunction(H, unary, fold));
  tx.put(makeContract(A, H, domain, Array{"eq", r, x}, {}, Object{}, invariant));
  tx.put(makeFunction(F, unary, Array{"add", 10, call}));
  tx.put(makeFunction(G, unary, Array{"add", x, 10}));
  auto snapshot = tx.commit();
  EquivalenceChecker exact(store, snapshot, snapshot);
  EXPECT_EQ(exact.compare(F, G, domain).status, Status::Unsupported);
  EquivalenceOptions cuts{.leftContracts = {A}};
  EquivalenceChecker check(store, snapshot, snapshot, cuts);
  auto proof = check.compare(F, G, domain);
  ASSERT_TRUE(proof.proven());
  EXPECT_EQ(proof.details.at("mode"), Value("contracts"));
  auto gap = check.compare(F, G);
  ASSERT_EQ(gap.status, Status::Unknown);
  EXPECT_EQ(gap.details.at("counterexample").at("reason"), Value("callee_precondition"));
  EXPECT_FALSE(gap.reusable);
  EXPECT_THROW(check.compare(G, F), Error);
  // A new implementation proving the same summary need not re-solve the caller.
  auto edit = store.begin();
  edit.put(
      makeFunction(H, unary, Array{"fold", MaxIterations, x, 0, Array{"sub", local, -1}}));
  EquivalenceChecker green(store, edit.preview(), snapshot, cuts);
  EXPECT_EQ(green.compare(F, G, domain).value(), proof.value());
  auto stats = green.statistics(true);
  EXPECT_EQ(stats.at("left_queries").at("verify_contract").at("executed"), Value(1));
  EXPECT_EQ(stats.at("queries").at("equivalence").at("reused"), Value(1));
  edit.put(
      makeFunction(H, unary, Array{"fold", MaxIterations, x, 0, Array{"add", local, 2}}));
  EquivalenceChecker invalid(store, edit.preview(), snapshot, cuts);
  auto rejected = invalid.compare(F, G, domain);
  EXPECT_EQ(rejected.status, Status::Unsupported);
  EXPECT_EQ(rejected.details.at("node"), Value(A.str()));
  EXPECT_EQ(invalid.statistics(true).at("queries").at("equivalence").at("reused"), Value(0));
  cuts.cache = CacheMode::Disabled;
  EquivalenceChecker fresh(store, edit.preview(), snapshot, cuts);
  EXPECT_EQ(fresh.compare(F, G, domain).value(), rejected.value());
}

TEST(Equivalence, AbstractValuesAreIndependentAcrossViewsAndAllCasesAreRequired) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, x));
  tx.put(makeContract(A, F, true, true));
  tx.put(makeFunction(G, unary, Array{"add", x, 1}));
  tx.put(makeContract(B, G, true, true));
  auto snapshot = tx.commit();
  EquivalenceChecker check(store, snapshot, snapshot,
                           {.leftContracts = {A}, .rightContracts = {B}});
  auto weak = check.compare(F, G);
  ASSERT_EQ(weak.status, Status::Unknown);
  EXPECT_TRUE(weak.details.at("counterexample").at("abstract").boolean());
  EXPECT_FALSE(weak.reusable);
  auto edit = store.begin();
  edit.put(makeContract(A, F, true, Array{"le", r, x}));
  edit.put(makeContract(B, F, true, Array{"ge", r, x}));
  EquivalenceChecker stronger(store, edit.preview(), snapshot, {.leftContracts = {B, A}});
  EXPECT_TRUE(stronger.compare(F, F).proven());
  EquivalenceChecker weaker(store, edit.preview(), snapshot, {.leftContracts = {B}});
  EXPECT_EQ(weaker.compare(F, F).status, Status::Unknown);
  EXPECT_THROW(EquivalenceChecker(store, snapshot, snapshot, {.rightContracts = {B, B}}),
               Error);
}
} // namespace
} // namespace graphc::test
