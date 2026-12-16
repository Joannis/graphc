#include "Solver.h"
#include "graphc/Verification/Verification.h"

namespace graphc {
namespace {
std::string runTest(Context &ctx, NodeID id, const Runner &runner) {
  auto test = ctx.read(id);
  if (test.kind != NodeKind::Test)
    throw Error("test", "expected test node", id.str());
  auto subject = NodeID::parse(test.payload.at("subject").string());
  const auto &args = test.payload.at("args").array();
  const auto &expected = test.payload.at("expected");
  if (test.payload.object().size() != 3 ||
      test.dependencies != std::vector<Dependency>{{subject, DependencyKind::Implementation}})
    throw Error("test", "invalid test fields or dependencies", id.str());
  auto sig = readSignature(ctx, subject);
  sig.validate(args);
  if (scalarType(expected) != sig.result)
    throw Error("type", "expected value has wrong result type", id.str());
  Object details{{"args", args}, {"expected", expected}};
  Status status = Status::Failed;
  try {
    auto actual = runner.execute(ctx, subject, args);
    ctx.event("jit_link");
    status = actual == expected ? Status::Passed : Status::Failed;
    details["actual"] = std::move(actual);
  } catch (const Error &error) {
    details["diagnostic"] = diagnostic(error);
    if (error.code == "timeout") {
      status = Status::Timeout;
      ctx.nonReusable();
    } else if (error.code != "assertion" && error.code != "division" &&
               error.code != "depth") {
      // Worker, compilation or resource failures are not observations about the value.
      status = Status::Unknown;
      ctx.nonReusable();
    } else {
      ctx.event("jit_link");
    }
  }
  return encode(Object{
      {"status", name(status)}, {"subject", subject.str()}, {"details", std::move(details)}});
}
} // namespace

Node testNode(NodeID id, Value payload, Value metadata) {
  auto subject = NodeID::parse(payload.at("subject").string());
  if (payload.object().size() != 3 || payload.at("args").array().size() > MaxParameters)
    throw Error("test", "expected subject, args and expected value", id.str());
  for (const auto &arg : payload.at("args").array())
    scalarType(arg);
  scalarType(payload.at("expected"));
  return Node(id, NodeKind::Test, std::move(payload),
              {{subject, DependencyKind::Implementation}}, std::move(metadata));
}

Node makeTest(NodeID id, NodeID subject, Array args, Value expected, Value metadata) {
  return testNode(id,
                  Object{{"subject", subject.str()},
                         {"args", std::move(args)},
                         {"expected", std::move(expected)}},
                  std::move(metadata));
}
void registerVerification(Engine &engine, const Target &target, const Runner &runner,
                          SolverOptions solver) {
  registerCompiler(engine, target);
  detail::registerContracts(engine, solver);
  engine.define(
      "run_test", GRAPHC_TEST_VERSION,
      Object{{"target", target.identity()}, {"runtime", runner.identity()}, {"semantics", 1}},
      [runner](Context &ctx, NodeID id, const Value &) { return runTest(ctx, id, runner); });
}
} // namespace graphc
