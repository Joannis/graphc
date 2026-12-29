#include "graphc/Runtime/Runner.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Runtime/Protocol.h"
#include <gtest/gtest.h>
#include <llvm/ADT/ScopeExit.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("f"), G = NodeID::named("g");
const Value x = Array{"arg", 0}, y = Array{"arg", 1};
constexpr auto I = Type::I64, B = Type::Bool;
const Signature unary{{I}, I};

template <class Call> void expectFailure(std::string code, Call call, NodeID node) {
  try {
    call();
    FAIL() << "expected " << code;
  } catch (const Error &error) {
    EXPECT_EQ(error.code, code) << error.what();
    if (code != "timeout") {
      EXPECT_EQ(error.node, node.str());
    }
  }
}

TEST(Runner, ReproductionPinsApplyToEveryLinkedObjectBeforeWorkerStart) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, Array{"call", G.str(), x}));
  tx.put(makeFunction(G, unary, Array{"add", x, 1}));
  auto snapshot = tx.commit();
  Engine e(store, snapshot, CacheMode::Disabled);
  registerCompiler(e, Target::native());
  Runner::ObjectPins pins{{F, e.run("compile", F).output}};
  Runner absent{"/graphc-tests/no-worker"};
  auto rejected = [&] { absent.execute(e, F, {41}, nullptr, nullptr, nullptr, &pins); };
  expectFailure("nonreproducible", rejected, G);
  pins[G] = pins[F];
  expectFailure("nonreproducible", rejected, G);
  pins[G] = e.run("compile", G).output;
  EXPECT_EQ(runner.execute(e, F, {41}, nullptr, nullptr, nullptr, &pins), Value(42));
  pins.erase(F);
  expectFailure("nonreproducible", rejected, F);
}

TEST(Runner, CancelledNativeExportLeavesNoOutputOrStaging) {
  llvm::SmallString<128> path;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("graphc-native-cancel", path));
  std::filesystem::path directory(path.str().str());
  llvm::scope_exit cleanup([&] {
    std::error_code error;
    std::filesystem::remove_all(directory, error);
  });
  const auto database = directory / "program.db";
  const auto output = directory / "program";
  Store store(database.string());
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, x));
  auto snapshot = tx.commit();
  Engine engine(store, snapshot);
  registerCompiler(engine, Target::native());
  auto units = compileUnits(engine, F, 1, UnitOutput::Object);
  std::atomic<bool> cancel{true};
  InvocationControl control{&cancel};
  try {
    linkCachedExecutable(snapshot, F, units, output, DefaultMemoryBytes,
                         {database, {}, control});
    FAIL() << "expected native export cancellation";
  } catch (const Error &error) {
    EXPECT_EQ(error.code, "cancelled");
  }
  EXPECT_FALSE(std::filesystem::exists(output));
  for (const auto &entry : std::filesystem::directory_iterator(directory))
    EXPECT_FALSE(entry.path().filename().string().starts_with(".graphc-link-"));
}

TEST(Runner, PureGridRetainsFullGuardIndexAndChecksClosurePins) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, Array{"call", G.str(), x}));
  tx.put(makeFunction(G, unary, Array{"div", 120, x}));
  Engine engine(store, tx.commit());
  registerCompiler(engine, Target::native());
  Runner::ObjectPins pins{{F, engine.run("compile", F).output},
                          {G, engine.run("compile", G).output}};
  Runner::Grid grid{pins, std::chrono::steady_clock::now() + std::chrono::seconds(30)};
  Array two{2}, zero{0};
  std::vector<Runner::Row> rows(protocol::MaxGrid, two);
  auto values = runner.executeGrid(engine, F, rows, grid);
  ASSERT_EQ(values.size(), rows.size());
  EXPECT_EQ(values.front(), 60);
  EXPECT_EQ(values.back(), 60);
  EXPECT_THROW(runner.executeRows(engine, F, rows), Error);
  rows.back() = zero;
  try {
    runner.executeGrid(engine, F, rows, grid);
    FAIL() << "expected a guard";
  } catch (const GuardFailure &error) {
    EXPECT_EQ(error.index, rows.size() - 1);
    EXPECT_EQ(error.node, G.str());
    EXPECT_EQ(error.code, "division");
    EXPECT_TRUE(error.location);
  }
  rows.emplace_back(two);
  EXPECT_THROW(runner.executeGrid(engine, F, rows, grid), Error);
  rows.pop_back();
  pins.erase(G);
  expectFailure("nonreproducible", [&] { runner.executeGrid(engine, F, rows, grid); }, G);
}

TEST(Runner, ArgumentAndCalleeReferencesAtMaximumExpressionDepth) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(G, Signature{{}, I}, 41));
  const Signature select{{B, I}, I};
  Value body = Array{"if", x, y, Array{"call", G.str()}};
  for (size_t i = 1; i < MaxExpressionDepth; ++i)
    body = Array{"add", std::move(body), 0};
  tx.put(makeFunction(F, select, body));
  Engine e(store, tx.commit());
  registerCompiler(e, Target::native());
  EXPECT_EQ(runner.execute(e, F, {true, 42}), Value(42));
  EXPECT_EQ(runner.execute(e, F, {false, 0}), Value(41));
  expectFailure("limit", [&] { makeFunction(F, select, Array{"add", body, 1}); }, F);
}

TEST(Runner, WrappingArithmeticLazyBranchesAndGuards) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, Signature{{I, I}, I},
                      Array{"if", Array{"eq", x, 0}, 42, Array{"div", x, y}}));
  tx.put(makeFunction(G, unary, Array{"assert", Array{"ne", x, -1}, Array{"add", x, 1}}));
  Engine e(store, tx.commit());
  registerCompiler(e, Target::native());
  EXPECT_EQ(runner.execute(e, F, {0, 0}), Value(42));
  EXPECT_EQ(runner.execute(e, F, {-7, 2}), Value(-3));
  EXPECT_EQ(runner.execute(e, G, {INT64_MAX}), Value(INT64_MIN));
  expectFailure("division", [&] { runner.execute(e, F, {1, 0}); }, F);
  expectFailure("division", [&] { runner.execute(e, F, {INT64_MIN, -1}); }, F);
  expectFailure("assertion", [&] { runner.execute(e, G, {-1}); }, G);
  EXPECT_THROW(runner.execute(e, F, {true, false}), Error);
  EXPECT_EQ(e.stats("compile").executions, 2u);
}

TEST(Runner, BooleanABIMutualRecursionAndDepthBudget) {
  Store store(":memory:");
  auto tx = store.begin();
  Signature sig{{I, B}, B};
  auto recurse = [&](NodeID target) {
    return Array{"call", target.str(), Array{"sub", x, 1}, y};
  };
  auto done = Array{"le", x, 0};
  tx.put(makeFunction(F, sig, Array{"if", done, y, recurse(G)}));
  tx.put(makeFunction(G, sig, Array{"if", done, Array{"not", y}, recurse(F)}));
  Engine e(store, tx.commit());
  registerCompiler(e, Target::native(2));
  EXPECT_EQ(runner.execute(e, F, {10, true}), Value(true));
  EXPECT_EQ(runner.execute(e, F, {11, true}), Value(false));
  EXPECT_EQ(runner.execute(e, G, {12, false}), Value(true));
  expectFailure("depth", [&] { runner.execute(e, F, {MaxCallDepth, true}); }, F);
}

TEST(Runner, TimeoutKillsWorkerAndCompilerRemainsUsable) {
  Store store(":memory:");
  auto tx = store.begin();
  auto call = Array{"call", F.str(), Array{"sub", x, 1}};
  tx.put(makeFunction(F, unary, Array{"if", Array{"lt", x, 1}, 1, Array{"add", call, call}}));
  Engine e(store, tx.commit());
  registerCompiler(e, Target::native());
  auto limited = runner;
  limited.timeout = std::chrono::milliseconds{150};
  expectFailure("timeout", [&] { limited.execute(e, F, {55}); }, F);
  EXPECT_EQ(runner.execute(e, F, {5}), Value(32));
  EXPECT_EQ(e.stats("compile").executions, 1u);
}

TEST(Runner, BoundedBatchPreservesOrderChecksEveryInputAndReportsGuardIndex) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(F, unary, Array{"div", 50, x}));
  tx.put(makeFunction(G, {{I}, B}, Array{"lt", x, 0}));
  Engine e(store, tx.commit());
  registerCompiler(e, Target::native(2));
  std::vector<Array> batch;
  Array quotients, signs;
  for (size_t i = 1; i <= protocol::MaxCases; ++i) {
    auto n = static_cast<int64_t>(i) * (i % 2 ? -1 : 1);
    batch.push_back({n});
    quotients.emplace_back(50 / n);
    signs.emplace_back(n < 0);
  }
  EXPECT_EQ(runner.executeMany(e, F, batch), quotients);
  EXPECT_EQ(runner.executeMany(e, G, batch), signs);
  batch[127] = {0};
  batch[129] = {0};
  try {
    runner.executeMany(e, F, batch);
    FAIL() << "division by zero should stop the batch";
  } catch (const GuardFailure &failure) {
    EXPECT_EQ(failure.index, 127u);
    EXPECT_EQ(failure.node, F.str());
    EXPECT_EQ(failure.code, "division");
  }
  batch.back() = {false};
  auto hits = e.stats("compile").memoryHits;
  EXPECT_THROW(runner.executeMany(e, F, batch), Error);
  batch.back() = {2};
  batch.push_back({2});
  EXPECT_THROW(runner.executeMany(e, F, batch), Error);
  EXPECT_THROW(runner.executeMany(e, F, {}), Error);
  EXPECT_EQ(e.stats("compile").memoryHits, hits);
  EXPECT_EQ(e.stats("compile").executions, 2u);
}
} // namespace
} // namespace graphc::test
