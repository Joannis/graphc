#include "Mutation.h"
#include "Construction.h"
#include "Structural.h"
#include "graphc/Packages/Package.h"
#include "graphc/Verification/Equivalence.h"
#include <algorithm>

namespace graphc::api {
namespace {
constexpr size_t MaxMutations = 512;
constexpr size_t MaxTests = 128;
constexpr size_t MaxWitnessBytes = 4096;

std::set<NodeID> relevantTests(const Snapshot &snapshot, NodeID subject, size_t limit) {
  std::set<NodeID> tests;
  for (auto function : structural::affectedFunctions(snapshot, snapshot, {subject}))
    for (auto edge : snapshot.incoming(function))
      if (snapshot.at(edge.target).kind == NodeKind::Test) {
        tests.insert(edge.target);
        if (tests.size() > limit)
          throw Error("limit", "mutation testing supports at most " + std::to_string(limit) +
                                   " affected tests");
      }
  return tests;
}

// Measure ordinary executable tests and compiler queries across detached views.
struct Trial {
  Engine engine;
  Engine &total;

  Trial(Store &store, Snapshot view, const SessionOptions &options, Engine &total)
      : engine(store, std::move(view), options.cache, total.invocation()), total(total) {
    registerVerification(engine, options.target, options.runner, options.solver);
  }
  ~Trial() { total.includeStatistics(engine); }
};

std::optional<Evidence> firstFailure(Engine &engine, const std::set<NodeID> &tests) {
  std::optional<Evidence> inconclusive;
  for (auto id : tests) {
    auto evidence = checkObligation(engine, id);
    if (evidence.status == Status::Failed)
      return evidence;
    if (evidence.status != Status::Passed && !inconclusive)
      inconclusive = std::move(evidence);
  }
  return inconclusive;
}

Evidence replay(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                Engine &total, const Node &test) {
  auto draft = store.scratch(snapshot);
  draft.putExact(test);
  Trial trial(store, draft.preview(), options, total);
  return checkObligation(trial.engine, test.id);
}

std::optional<Node> regression(NodeID subject, const Value &example) {
  const auto *expected = example.at("left").find("result");
  if (!expected || flag(example, "abstract") || !flag(example, "canonical"))
    return {};
  const auto &args = example.at("args").array();
  auto identity = encode(Array{subject.str(), args, *expected});
  if (identity.size() > MaxWitnessBytes)
    return {};
  auto test = NodeID::named("mutation-test/1/" + identity);
  return makeTest(test, subject, args, *expected, Object{{"name", "Mutation regression"}});
}
Value checkMutations(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                     const Value &args, size_t testLimit, InvocationControl control = {}) {
  const auto subject = id(args);
  const auto &node = snapshot.at(subject);
  if (node.kind != NodeKind::Function)
    throw Error("kind", "mutation testing expects a function", subject.str());
  if (auto lock = packages::installed(snapshot); lock && lock->owners.contains(subject))
    throw Error("package", "mutation testing expects a local function", subject.str());
  if (!options.target.isNative())
    throw Error("target", "mutation testing requires a matching native test worker");
  const auto &request = args.find("request") ? args.at("request") : Value(Object{});
  for (const auto &[key, value] : request.object())
    if (key != "path" && key != "expression_id" && key != "offset" && key != "candidates" &&
        key != "generate" && key != "max_tests" && key != "requires")
      throw Error("field", "unknown mutation test field: " + key);
  if (request.find("path") && request.find("expression_id"))
    throw Error("field", "select a single mutation focus");
  const auto requestedOffset =
      request.find("offset") ? request.at("offset").unsignedInteger() : 0;
  if (requestedOffset >= MaxMutations)
    throw Error("range", "offset must be 0..511");
  const auto offset = static_cast<size_t>(requestedOffset);
  const auto limit = construction::bound(request, "candidates", 16, 64);
  const auto maxTests = construction::bound(request, "max_tests", 4, 8);
  const bool generate = flag(request, "generate") || flag(args, "stage");
  const auto &domain = request.find("requires") ? request.at("requires") : Value(true);
  if (encode(domain).size() > MaxWitnessBytes)
    throw Error("limit", "mutation comparison domain exceeds 4 KiB");

  Engine base(store, snapshot, options.cache, control);
  registerVerification(base, options.target, options.runner, options.solver);
  auto fn = Function::deserialize(base.run("type_check", subject).bytes);
  if (fn.sig.effects != Effects{} || !fn.sig.capabilities.empty() ||
      fn.sig.hasCollections() || fn.taskGroup)
    throw Error("unsupported", "mutation testing expects a pure inline function",
                subject.str());
  if (encode(node.payload.at("body")).size() > 32768)
    throw Error("limit", "mutation test body exceeds 32 KiB", subject.str());
  (void)checkPredicate(domain, fn.sig, false, "requires");
  auto edits = mutation::grammar(node, fn, request, {}, MaxMutations + 1);
  const auto tests = relevantTests(snapshot, subject, testLimit);
  Object result{{"id", subject.str()},
                {"revision", node.revision.hex()},
                {"snapshot", snapshot.digest().hex()},
                {"baseline_tests", tests.size()},
                {"staged", false}};
  Array changes, items;
  Object counts{{"killed", 0},
                {"survived", 0},
                {"equivalent", 0},
                {"inconclusive", 0},
                {"rejected", 0}};
  size_t generatedKills = 0;
  uint64_t solverChecks = 0, comparisonExecutions = 0, comparisonReuses = 0;
  auto finish = [&](std::string_view status) {
    control.check();
    result["ok"] = status == "completed";
    result["status"] = status;
    result["changes"] = std::move(changes);
    result["items"] = std::move(items);
    result["counts"] = std::move(counts);
    result["generated_kills"] = generatedKills;
    result["stats"] = statistics(base, flag(args, "verbose"));
    result["equivalence_stats"] = Object{{"solver_checks", solverChecks},
                                         {"executed", comparisonExecutions},
                                         {"reused", comparisonReuses}};
    return Value(std::move(result));
  };
  if (auto failure = firstFailure(base, tests)) {
    result["baseline_failure"] = failure->value();
    return finish("baseline_failed");
  }

  std::vector<Node> generated;
  auto inspect = [&](const mutation::Edit &edit, Object &item) -> std::string_view {
    auto draft = store.scratch(snapshot);
    stageProposal(draft, {Object{{"op", "graph.mutate"},
                                 {"args", Object{{"id", subject.str()},
                                                 {"if_revision", node.revision.hex()},
                                                 {"edits", Array{edit.value()}}}}}});
    auto mutant = draft.preview();
    item["revision"] = mutant.at(subject).revision.hex();
    if (mutant.at(subject).revision == node.revision)
      return "equivalent";
    Trial trial(store, mutant, options, base);
    (void)trial.engine.run("type_check", subject);
    if (auto failure = firstFailure(trial.engine, tests)) {
      item["test"] = failure->obligation.str();
      item["test_status"] = name(failure->status);
      return failure->status == Status::Failed ? "killed" : "inconclusive";
    }

    if (!generated.empty()) {
      for (const auto &test : generated)
        draft.putExact(test);
      Trial expanded(store, draft.preview(), options, base);
      for (const auto &test : generated)
        if (checkObligation(expanded.engine, test.id).status == Status::Failed) {
          ++generatedKills;
          item["generated_test"] = test.id.str();
          return "survived";
        }
    }

    EquivalenceChecker checker(store, snapshot, mutant, {options.solver, options.cache});
    auto comparison = checker.compare(subject, subject, domain);
    auto stats = checker.statistics(true);
    solverChecks += stats.at("solver_checks").unsignedInteger();
    if (auto *query = stats.at("queries").find("equivalence")) {
      comparisonExecutions += query->at("executed").unsignedInteger();
      comparisonReuses += query->at("reused").unsignedInteger();
    }
    item["comparison"] = name(comparison.status);
    if (comparison.proven())
      return "equivalent";
    if (comparison.status != Status::Disproven) {
      if (auto reason = comparison.details.find("reason"); reason != comparison.details.end())
        item["reason"] = reason->second;
      return "inconclusive";
    }
    if (!generate || generated.size() == maxTests)
      return "survived";
    auto example = comparison.details.find("counterexample");
    if (example == comparison.details.end())
      return "survived";
    auto test = regression(subject, example->second);
    if (!test || snapshot.find(test->id) || draft.find(test->id))
      return "survived";
    auto original = replay(store, snapshot, options, base, *test);
    auto modified = replay(store, mutant, options, base, *test);
    if (original.status != Status::Passed || modified.status != Status::Failed) {
      item["replay"] =
          Object{{"original", name(original.status)}, {"mutant", name(modified.status)}};
      return "survived";
    }
    ++generatedKills;
    item["generated_test"] = test->id.str();
    changes.emplace_back(Object{{"op", "graph.create"},
                                {"args", Object{{"id", test->id.str()},
                                                {"kind", "test"},
                                                {"payload", test->payload},
                                                {"metadata", test->metadata}}}});
    generated.push_back(std::move(*test));
    return "survived";
  };

  const auto available = std::min(edits.size(), MaxMutations);
  const auto end = std::min(offset + limit, available);
  result["available"] = available;
  result["grammar_truncated"] = edits.size() > MaxMutations;
  if (end < available)
    result["next_offset"] = end;
  for (size_t index = offset; index < end; ++index) {
    control.check();
    const auto &edit = edits[index];
    Object item{{"index", index}, {"path", edit.path}};
    if (encode(edit.body).size() <= 512)
      item["replacement"] = edit.body;
    std::string_view status;
    try {
      status = inspect(edit, item);
    } catch (const Error &error) {
      control.check();
      status = "rejected";
      item["diagnostic"] = diagnostic(error);
    }
    item["status"] = status;
    auto &count = counts.find(status)->second;
    count = count.unsignedInteger() + 1;
    items.emplace_back(std::move(item));
  }
  return finish("completed");
}
} // namespace

Value mutationTest(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                   const Value &args) {
  return checkMutations(store, snapshot, options, args, MaxTests);
}

Value adversarialVerification(Store &store, const Snapshot &snapshot,
                              const SessionOptions &options, NodeID subject,
                              InvocationControl control) {
  auto bounded = options;
  bounded.solver.timeoutMs = std::min(bounded.solver.timeoutMs, 250u);
  return checkMutations(
      store, snapshot, bounded,
      Object{{"id", subject.str()},
             {"request", Object{{"candidates", 4}, {"generate", true}, {"max_tests", 1}}}},
      16, control);
}
} // namespace graphc::api

namespace graphc {
size_t reportMutationTests(Object &report, const Snapshot &snapshot, const Snapshot *baseline,
                           const SessionOptions &options, const Value &request,
                           size_t subjectLimit) {
  const auto *enabled = request.find("mutation_testing");
  if (!options.mutationTesting || (enabled && !enabled->boolean()) ||
      !report.at("ok").boolean())
    return 0;
  if (!options.target.isNative()) {
    report["mutation_testing"] = Object{{"status", "unsupported_target"}};
    return 0;
  }

  auto selected = request.find("id") ? std::vector{api::id(request)}
                  : baseline         ? snapshot.changesFrom(*baseline)
                                     : snapshot.select({NodeKind::Function});
  auto installed = packages::installed(snapshot);
  auto bounded = options;
  bounded.solver.timeoutMs = std::min(bounded.solver.timeoutMs, 250u);
  // Keep speculative compilation and tests out of the publication cache.
  // A report can still reuse observations across its own detached trials.
  std::optional<Store> cache;
  Array subjects;
  size_t remaining = 0;
  for (auto subject : selected) {
    const auto *node = snapshot.find(subject);
    if (!node || node->kind != NodeKind::Function ||
        (installed && installed->owners.contains(subject)))
      continue;
    if (baseline && !request.find("id") && baseline->revisionOf(subject) == node->revision)
      continue;
    if (subjects.size() >= subjectLimit) {
      ++remaining;
      continue;
    }
    try {
      if (!cache)
        cache.emplace(":memory:");
      auto assessment =
          api::checkMutations(
              *cache, snapshot, bounded,
              Object{{"id", subject.str()},
                     {"request",
                      Object{{"candidates", 4}, {"generate", true}, {"max_tests", 1}}}},
              16)
              .object();
      assessment.erase("stats");
      assessment.erase("equivalence_stats");
      subjects.emplace_back(std::move(assessment));
    } catch (const Error &error) {
      subjects.emplace_back(Object{
          {"id", subject.str()}, {"status", "skipped"}, {"diagnostic", diagnostic(error)}});
    }
  }
  const auto assessed = subjects.size();
  report["mutation_testing"] = Object{
      {"status", "completed"}, {"subjects", std::move(subjects)}, {"remaining", remaining}};
  return assessed;
}
} // namespace graphc
