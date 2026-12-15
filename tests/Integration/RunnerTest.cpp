#include "graphc/Runtime/Runner.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto F = NodeID::named("f"), G = NodeID::named("g");
const Value x = Array{"arg", 0}, y = Array{"arg", 1};
constexpr Type I = Type::I64, B = Type::Bool;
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
} // namespace
} // namespace graphc::test
