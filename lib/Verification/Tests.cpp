#include "../Semantics/Sites.h"
#include "Sampling.h"
#include "Solver.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Verification/Verification.h"
#include <algorithm>

namespace graphc {
namespace {
struct Test {
  NodeID subject;
  TestSuite suite;
  std::optional<Expr> predicate;
  std::optional<Input> input{};
  bool sampled() const { return suite == TestSuite::Property || suite == TestSuite::Fuzz; }
};

Test parseTest(NodeID id, const Value &payload, const Signature *sig) {
  Test test{NodeID::parse(payload.at("subject").string()), TestSuite::Unit, {}};
  const auto *label = payload.find("suite");
  if (auto *input = payload.find("input"))
    test.input = Input::parse(*input);
  if (sig && sig->effects.input != bool(test.input))
    throw Error("effects",
                sig->effects.input ? "missing test input snapshot"
                                   : "pure function does not accept a test input",
                id.str());
  size_t fields = payload.object().size() - (test.input ? 1 : 0);
  if (label) {
    auto &name = label->string();
    if (name == "integration")
      test.suite = TestSuite::Integration;
    else if (name == "property")
      test.suite = TestSuite::Property;
    else if (name == "fuzz")
      test.suite = TestSuite::Fuzz;
    else if (name != "unit")
      throw Error("test", "unknown test suite", id.str());
  }
  if (test.sampled()) {
    bool property = test.suite == TestSuite::Property;
    if (fields != (property ? 5u : 4u))
      throw Error("test", "invalid fields for generated test", id.str());
    payload.at("seed").integer();
    auto count = payload.at("cases").integer();
    if (count < 1 || count > static_cast<int64_t>(protocol::MaxCases))
      throw Error("limit", "expected 1..256 test cases", id.str());
    if (property) {
      const auto &predicate = payload.at("predicate");
      if (sig)
        test.predicate = checkPredicate(predicate, *sig, true);
    }
  } else {
    if (fields != (label ? 4u : 3u))
      throw Error("test", "expected subject, args, expected and optional suite", id.str());
    const auto &args = payload.at("args").array();
    if (args.size() > MaxParameters)
      throw Error("test", "too many test arguments", id.str());
    auto &expected = payload.at("expected");
    if (sig) {
      sig->validate(args);
      try {
        sig->result.validate(expected);
      } catch (const Error &error) {
        throw Error("type", "expected result " + std::string(error.what()), id.str());
      }
    }
  }
  return test;
}

bool checkResults(const Test &test, const Value &payload, const std::vector<Array> &inputs,
                  const Array &results, Object &details) {
  if (!test.sampled()) {
    details["actual"] = results.front();
    return results.front() == details.at("expected");
  }
  details["outputs"] = hash("test-outputs", encode(results)).hex();
  if (!test.predicate)
    return true;
  for (size_t i = 0; i < inputs.size(); ++i) {
    std::string reason = "predicate";
    const auto &source = payload.at("predicate");
    std::optional<DiagnosticLocation> location;
    try {
      if (detail::evaluateProperty(*test.predicate, source, inputs[i], results[i],
                                   test.input ? test.input->bytes() : std::string_view{}))
        continue;
    } catch (const Error &error) {
      if (error.code != "predicate_division" && error.code != "predicate_bounds" &&
          error.code != "predicate_variant")
        throw;
      reason = error.code;
      location = error.location;
    }
    if (!location)
      location = detail::sourceLocation("predicate", source, 1);
    details["counterexample"] = Object{{"case", i},
                                       {"args", inputs[i]},
                                       {"actual", results[i]},
                                       {"reason", reason},
                                       {"location", describeLocation(*location)}};
    return false;
  }
  return true;
}

std::string runTest(Context &ctx, NodeID id, const Runner &runner) {
  auto node = ctx.read(id);
  if (node.kind != NodeKind::Test)
    throw Error("test", "expected test node", id.str());
  const auto &payload = node.payload;
  auto subject = NodeID::parse(payload.at("subject").string());
  if (node.dependencies != std::vector<Dependency>{{subject, DependencyKind::Implementation}})
    throw Error("test", "invalid test dependencies", id.str());
  auto sig = readSignature(ctx, subject);
  auto test = parseTest(id, payload, &sig);
  if (test.suite == TestSuite::Integration) {
    const auto &edges = ctx.read(subject).dependencies;
    if (std::none_of(edges.begin(), edges.end(), [&](auto edge) {
          return edge.kind == DependencyKind::Implementation && edge.target != subject;
        }))
      throw Error("integration", "integration subject must call another function", id.str());
  }
  Object details;
  if (test.input)
    details["input"] = test.input->identity();
  std::vector<Array> cases;
  if (test.suite != TestSuite::Unit)
    details["suite"] = payload.at("suite");
  if (test.sampled()) {
    auto seed = payload.at("seed").integer();
    cases = detail::samples(sig, seed, payload.at("cases").integer());
    details["seed"] = seed;
    details["generator"] = 1;
    details["cases"] = cases.size();
    details["inputs"] = hash("test-inputs", encode(Array(cases.begin(), cases.end()))).hex();
  } else {
    cases.push_back(payload.at("args").array());
    details["args"] = cases.front();
    details["expected"] = payload.at("expected");
  }
  Status status = Status::Failed;
  try {
    auto results =
        runner.executeMany(ctx, subject, cases, test.input ? &*test.input : nullptr);
    ctx.event("jit_link");
    ctx.event("test_case", cases.size());
    status = checkResults(test, payload, cases, results, details) ? Status::Passed
                                                                  : Status::Failed;
  } catch (const GuardFailure &failure) {
    ctx.event("jit_link");
    ctx.event("test_case", failure.index + 1);
    details["diagnostic"] = diagnostic(failure);
    if (test.sampled())
      details["counterexample"] = Object{{"case", failure.index},
                                         {"args", cases.at(failure.index)},
                                         {"reason", failure.code}};
  } catch (const Error &error) {
    details["diagnostic"] = diagnostic(error);
    status = error.code == "timeout" ? Status::Timeout : Status::Unknown;
    ctx.nonReusable();
  }
  return encode(Object{
      {"status", name(status)}, {"subject", subject.str()}, {"details", std::move(details)}});
}
} // namespace

void checkTest(NodeID id, const Value &payload, const Signature &signature) {
  parseTest(id, payload, &signature);
}

Node testNode(NodeID id, Value payload, Value metadata) {
  auto test = parseTest(id, payload, nullptr);
  if (test.input)
    std::get<Object>(payload.data)["input"] = test.input->value();
  if (test.suite == TestSuite::Unit)
    std::get<Object>(payload.data).erase("suite");
  return Node(id, NodeKind::Test, std::move(payload),
              {{test.subject, DependencyKind::Implementation}}, std::move(metadata));
}

Node makeTest(NodeID id, NodeID subject, Array args, Value expected, Value metadata,
              TestSuite kind, const Input *input) {
  Object fields{{"subject", subject.str()},
                {"args", std::move(args)},
                {"expected", std::move(expected)}};
  if (input)
    fields["input"] = input->value();
  if (kind == TestSuite::Integration)
    fields.emplace("suite", "integration");
  else if (kind != TestSuite::Unit)
    throw Error("test", "expected unit or integration suite", id.str());
  return testNode(id, std::move(fields), std::move(metadata));
}

Node makePropertyTest(NodeID id, NodeID subject, int64_t seed, unsigned cases,
                      Value predicate, Value metadata, const Input *input) {
  Object fields{{"subject", subject.str()},
                {"suite", "property"},
                {"seed", seed},
                {"cases", cases},
                {"predicate", std::move(predicate)}};
  if (input)
    fields["input"] = input->value();
  return testNode(id, std::move(fields), std::move(metadata));
}

Node makeFuzzTest(NodeID id, NodeID subject, int64_t seed, unsigned cases, Value metadata,
                  const Input *input) {
  Object fields{
      {"subject", subject.str()}, {"suite", "fuzz"}, {"seed", seed}, {"cases", cases}};
  if (input)
    fields["input"] = input->value();
  return testNode(id, std::move(fields), std::move(metadata));
}

void registerVerification(Engine &engine, const Target &target, const Runner &runner,
                          SolverOptions solver) {
  registerCompiler(engine, target);
  detail::registerContracts(engine, solver);
  engine.define(
      "run_test", GRAPHC_TEST_VERSION,
      Object{{"target", target.identity()},
             {"runtime", runner.identity()},
             {"semantics", SemanticsVersion}},
      [runner](Context &ctx, NodeID id, const Value &) { return runTest(ctx, id, runner); });
}
} // namespace graphc
