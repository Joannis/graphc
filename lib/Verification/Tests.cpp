#include "../Semantics/Sites.h"
#include "Sampling.h"
#include "Solver.h"
#include "graphc/Runtime/Fixture.h"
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
  std::optional<Output> expectedOutput{};
  std::optional<FixtureRef> inputRef{}, outputRef{};
  bool sampled() const { return suite == TestSuite::Property || suite == TestSuite::Fuzz; }
  std::vector<Dependency> dependencies() const {
    std::vector<Dependency> deps{{subject, DependencyKind::Implementation}};
    if (inputRef)
      deps.push_back({inputRef->id, DependencyKind::Resource});
    if (outputRef && (!inputRef || inputRef->id != outputRef->id))
      deps.push_back({outputRef->id, DependencyKind::Resource});
    std::sort(deps.begin(), deps.end());
    return deps;
  }
};

Test parseTest(NodeID id, const Value &payload, const Signature *sig) {
  Test test{NodeID::parse(payload.at("subject").string()), TestSuite::Unit, {}};
  const auto *label = payload.find("suite");
  auto *input = payload.find("input");
  if (input) {
    test.inputRef = FixtureRef::parse(*input);
    if (!test.inputRef)
      test.input = Input::parse(*input);
  }
  if (sig && sig->effects.input != bool(input))
    throw Error("effects",
                sig->effects.input ? "missing test input snapshot"
                                   : "function does not declare the input effect",
                id.str());
  const auto *replay = payload.find("replay");
  if (sig && (sig->capabilities.empty() == bool(replay)))
    throw Error("replay",
                replay ? "function declares no external capabilities"
                       : "external tests require a recording",
                id.str());
  size_t fields = payload.object().size() - bool(input) - bool(replay);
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
    auto *output = payload.find("expected_output");
    if (output) {
      test.outputRef = FixtureRef::parse(*output);
      if (!test.outputRef)
        test.expectedOutput = Output::parse(*output);
      --fields;
    }
    if (sig && sig->effects.output != bool(output))
      throw Error("effects",
                  sig->effects.output ? "missing expected_output"
                                      : "function does not declare the output effect",
                  id.str());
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
  if (sig && replay)
    validateReplay(*replay, sig->capabilities,
                   test.sampled() ? payload.at("cases").unsignedInteger() : 1);
  return test;
}

bool compareOutput(const Output &expected, const Output &actual, Object &details) {
  details["output"] = actual.identity();
  auto a = expected.bytes(), b = actual.bytes();
  if (a == b)
    return true;
  auto offset = static_cast<size_t>(
      std::mismatch(a.begin(), a.end(), b.begin(), b.end()).first - a.begin());
  auto at = [offset](std::string_view bytes) -> Value {
    if (offset >= bytes.size())
      return {};
    return static_cast<unsigned char>(bytes[offset]);
  };
  details["output_mismatch"] =
      Object{{"offset", offset}, {"expected", at(a)}, {"actual", at(b)}};
  return false;
}

bool checkResults(const Test &test, const Type &type, const Value &payload,
                  const std::vector<Array> &inputs, const Array &results,
                  const std::vector<Output> &outputs, Object &details) {
  if (!test.sampled()) {
    details["actual"] = results.front();
    if (test.expectedOutput && !compareOutput(*test.expectedOutput, outputs.at(0), details))
      return false;
    return type.flatten(results.front()) == type.flatten(details.at("expected"));
  }
  details["outputs"] = hash("test-outputs", encode(results)).hex();
  if (!outputs.empty()) {
    Array identities;
    for (const auto &output : outputs)
      identities.emplace_back(output.identity());
    details["emissions"] = hash("test-emissions", encode(identities)).hex();
  }
  if (!test.predicate)
    return true;
  for (size_t i = 0; i < inputs.size(); ++i) {
    std::string reason = "predicate";
    const auto &source = payload.at("predicate");
    std::optional<DiagnosticLocation> location;
    try {
      if (detail::evaluateProperty(*test.predicate, source, inputs[i], results[i],
                                   test.input ? test.input->bytes() : std::string_view{},
                                   outputs.empty() ? std::string_view{}
                                                   : outputs.at(i).bytes()))
        continue;
    } catch (const Error &error) {
      if (error.code != "predicate_division" && error.code != "predicate_bounds" &&
          error.code != "predicate_variant" && error.code != "predicate_capacity" &&
          error.code != "predicate_unicode" && error.code != "predicate_numeric")
        throw;
      reason = error.code;
      location = error.location;
    }
    if (!location)
      location = detail::sourceLocation("predicate", source, 1);
    if (!outputs.empty())
      details["output"] = outputs.at(i).page(0, 256);
    details["counterexample"] = Object{{"case", i},
                                       {"args", inputs[i]},
                                       {"actual", results[i]},
                                       {"reason", reason},
                                       {"location", describeLocation(*location)}};
    return false;
  }
  return true;
}

std::string runTest(Context &ctx, NodeID id, const Runner &runner, bool native) {
  auto node = ctx.read(id);
  if (node.kind != NodeKind::Test)
    throw Error("test", "expected test node", id.str());
  const auto &payload = node.payload;
  auto subject = NodeID::parse(payload.at("subject").string());
  auto sig = readSignature(ctx, subject);
  auto test = parseTest(id, payload, &sig);
  if (node.dependencies != test.dependencies())
    throw Error("test", "invalid test dependencies", id.str());
  if (test.suite == TestSuite::Integration) {
    const auto &edges = ctx.read(subject).dependencies;
    if (std::none_of(edges.begin(), edges.end(), [&](auto edge) {
          return edge.kind == DependencyKind::Implementation && edge.target != subject;
        }))
      throw Error("integration", "integration subject must call another function", id.str());
  }
  if (!native) {
    // A compatible signed result can satisfy this query during cache lookup.
    // Reaching the body means we would have to execute on a different host.
    ctx.nonReusable();
    auto error =
        Error("target", "test requires a matching worker or cached evidence", id.str());
    return encode(Object{{"status", name(Status::Unsupported)},
                         {"subject", subject.str()},
                         {"details", Object{{"diagnostic", diagnostic(error)}}}});
  }
  if (test.inputRef)
    test.input.emplace(test.inputRef->read(ctx));
  if (test.outputRef) {
    // Both roles may refer to exactly the same bytes. Compare the full pin
    // before sharing the read, even in a cache-disabled validation run.
    if (test.inputRef == test.outputRef)
      test.expectedOutput.emplace(std::string(test.input->bytes()));
    else
      test.expectedOutput.emplace(test.outputRef->read(ctx));
  }
  ctx.event("test_execution");
  Object details;
  const auto *replay = payload.find("replay");
  if (replay)
    details["replay"] = replayIdentity(*replay);
  if (test.input)
    details["input"] = test.input->identity();
  if (test.expectedOutput)
    details["expected_output"] = test.expectedOutput->identity();
  std::vector<Array> cases;
  if (test.suite != TestSuite::Unit)
    details["suite"] = payload.at("suite");
  if (test.sampled()) {
    auto seed = payload.at("seed").integer();
    cases = detail::samples(sig, seed, payload.at("cases").integer());
    details["seed"] = seed;
    details["generator"] = 2;
    details["cases"] = cases.size();
    details["inputs"] = hash("test-inputs", encode(Array(cases.begin(), cases.end()))).hex();
  } else {
    cases.push_back(payload.at("args").array());
    details["args"] = cases.front();
    details["expected"] = payload.at("expected");
  }
  Status status = Status::Failed;
  try {
    std::vector<std::string> captured;
    auto results = runner.executeMany(ctx, subject, cases,
                                      test.input ? &*test.input : nullptr, &captured, replay);
    std::vector<Output> outputs;
    for (auto &row : captured)
      outputs.emplace_back(std::move(row));
    ctx.event("jit_link");
    ctx.event("test_case", cases.size());
    status = checkResults(test, sig.result, payload, cases, results, outputs, details)
                 ? Status::Passed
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
  if (test.expectedOutput)
    std::get<Object>(payload.data)["expected_output"] = test.expectedOutput->value();
  if (test.suite == TestSuite::Unit)
    std::get<Object>(payload.data).erase("suite");
  return Node(id, NodeKind::Test, std::move(payload), test.dependencies(),
              std::move(metadata));
}

Node makeTest(NodeID id, NodeID subject, Array args, Value expected, Value metadata,
              TestSuite kind, const Input *input, const Output *expectedOutput,
              const Value *replay) {
  Object fields{{"subject", subject.str()},
                {"args", std::move(args)},
                {"expected", std::move(expected)}};
  if (input)
    fields["input"] = input->value();
  if (expectedOutput)
    fields["expected_output"] = expectedOutput->value();
  if (replay)
    fields["replay"] = *replay;
  if (kind == TestSuite::Integration)
    fields.emplace("suite", "integration");
  else if (kind != TestSuite::Unit)
    throw Error("test", "expected unit or integration suite", id.str());
  return testNode(id, std::move(fields), std::move(metadata));
}

Node makePropertyTest(NodeID id, NodeID subject, int64_t seed, unsigned cases,
                      Value predicate, Value metadata, const Input *input,
                      const Value *replay) {
  Object fields{{"subject", subject.str()},
                {"suite", "property"},
                {"seed", seed},
                {"cases", cases},
                {"predicate", std::move(predicate)}};
  if (replay)
    fields["replay"] = *replay;
  if (input)
    fields["input"] = input->value();
  return testNode(id, std::move(fields), std::move(metadata));
}

Node makeFuzzTest(NodeID id, NodeID subject, int64_t seed, unsigned cases, Value metadata,
                  const Input *input, const Value *replay) {
  Object fields{
      {"subject", subject.str()}, {"suite", "fuzz"}, {"seed", seed}, {"cases", cases}};
  if (replay)
    fields["replay"] = *replay;
  if (input)
    fields["input"] = input->value();
  return testNode(id, std::move(fields), std::move(metadata));
}

void registerVerification(Engine &engine, const Target &target, const Runner &runner,
                          SolverOptions solver) {
  registerCompiler(engine, target);
  registerFixtures(engine);
  detail::registerContracts(engine, solver);
  engine.define("run_test", GRAPHC_TEST_VERSION,
                Object{{"target", target.identity()},
                       {"runtime", runner.identity()},
                       {"semantics", SemanticsVersion}},
                [runner, native = target.isNative()](Context &ctx, NodeID id, const Value &) {
                  return runTest(ctx, id, runner, native);
                });
}
} // namespace graphc
