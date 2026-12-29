#include "../Verification/Optimization.h"
#include "../Verification/Engineering.h"
#include "Experiment.h"
#include "Library.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <limits>
#include <set>

namespace graphc::api {
namespace {
namespace pgo = detail::pgo;

void allowed(const Value &request, std::initializer_list<std::string_view> names) {
  for (auto &[key, value] : request.object())
    if (std::find(names.begin(), names.end(), key) == names.end())
      throw Error("field", "unknown workload option: " + key);
}

size_t number(const Value &args, std::string_view key, size_t fallback) {
  return args.find(key) ? args.at(key).unsignedInteger() : fallback;
}

Value hotArgument(const Signature &sig, std::span<const Runner::Row> rows,
                  const Value &request) {
  if (request.find("specialize") && !flag(request, "specialize")) {
    if (request.find("argument") || request.find("minimum_percent"))
      throw Error("field", "argument and minimum_percent require specialization");
    return {};
  }
  auto percent = number(request, "minimum_percent", 60);
  if (!percent || percent > 100)
    throw Error("profile", "minimum_percent must be 1..100");
  auto index = number(request, "argument", sig.parameters.size());
  if (request.find("argument") && index >= sig.parameters.size())
    throw Error("profile", "invalid specialization argument");
  Value best;
  size_t highest = 0;
  for (size_t arg = 0; arg < sig.parameters.size(); ++arg) {
    if (request.find("argument") && arg != index)
      continue;
    auto &type = sig.parameters[arg];
    if (type.kind() != Type::Kind::Integer && type != Type::Bool) {
      if (request.find("argument"))
        throw Error("profile", "expected an integer or Boolean argument");
      continue;
    }
    std::map<std::string, size_t> counts;
    for (auto row : rows) {
      auto &value = row.get().at(arg);
      auto count = ++counts[encode(value)];
      if (count > highest && count * 100 >= percent * rows.size()) {
        highest = count;
        best = Object{{"argument", arg}, {"value", value}, {"count", count}};
      }
    }
  }
  return best;
}

Object measure(Engine &engine, const Runner &runner, NodeID id,
               std::span<const Runner::Row> inputs, size_t repetitions) {
  std::vector<uint64_t> times;
  auto outputs = runner.profileRows(engine, id, inputs, repetitions, times);
  engine.event("jit_link");
  Array samples;
  for (auto time : times)
    samples.emplace_back(time);
  std::sort(times.begin(), times.end());
  return {{"id", id.str()},
          {"binding", engine.run("profile_binding", id).output.hex()},
          {"samples_ns", std::move(samples)},
          {"median_ns", times.at(times.size() / 2)},
          {"result", hash("profile-results/1", encode(outputs)).hex()}};
}

void add(Transaction &staging, const Node &node, Array &changes) {
  if (auto *existing = staging.find(node.id)) {
    if (existing->revision == node.revision)
      return;
    if (!library::is(node, library::Optimization) ||
        !library::is(*existing, library::Optimization) ||
        node.payload.at("entry") != existing->payload.at("entry") ||
        node.payload.at("source") != existing->payload.at("source"))
      throw Error("conflict", "workload identity already in use", node.id.str());
    changes.emplace_back(Object{{"op", "graph.mutate"},
                                {"args", Object{{"id", node.id.str()},
                                                {"payload", node.payload},
                                                {"if_revision", existing->revision.hex()}}}});
    staging.putExact(library::record(node.id, node.payload, existing->metadata));
    return;
  }
  staging.putExact(node);
  changes.emplace_back(stdlib::creation(node));
}

Object observe(Store &store, Engine &engine, const SessionOptions &options, NodeID subject,
               const Value &request, const Value &values, bool discover = false) {
  allowed(request, {"candidates", "discover", "specialize", "minimum_percent", "argument",
                    "repetitions"});
  auto &snapshot = engine.view();
  auto sig = readSignature(snapshot, subject, true);
  std::vector<Runner::Row> inputs;
  if (values.array().empty() || values.array().size() > protocol::MaxCases)
    throw Error("limit", "expected 1..256 workload rows");
  for (auto &row : values.array())
    inputs.emplace_back(row.array());
  auto repetitions =
      number(request, "repetitions", std::max<size_t>(1, 16384 / inputs.size()));
  if (!repetitions || repetitions > protocol::ProfileMaxCalls / inputs.size())
    throw Error("limit", "expected 1..1048576 invocations per sample");
  std::vector<NodeID> candidates;
  std::set<NodeID> seen{subject};
  if (request.find("discover"))
    discover = flag(request, "discover");
  if (auto *list = request.find("candidates")) {
    if (list->array().size() > pgo::MaxAlternatives)
      throw Error("limit", "expected at most four alternatives");
    for (auto &item : list->array()) {
      auto candidate = NodeID::parse(item.string());
      if (!seen.insert(candidate).second)
        throw Error("profile", "duplicate source or alternative", candidate.str());
      candidates.push_back(candidate);
    }
  } else if (discover && sig.effects == Effects{} && sig.capabilities.empty() &&
             !sig.hasCollections()) {
    // UUID order is stable across snapshots. Bound both search and proof work.
    // Matching the interface is only a filter. evaluate() still proves each body.
    size_t scanned = 0;
    for (const auto &[key, node] : snapshot.nodes()) {
      if (++scanned > 512 || candidates.size() == pgo::MaxAlternatives)
        break;
      if (key == subject || key == pgo::tunedEntry(subject) ||
          node->kind != NodeKind::Function || node->payload.find("tasks") ||
          !node->payload.find("body"))
        continue;
      if (readSignature(snapshot, key, true) == sig)
        candidates.push_back(key);
    }
  }
  auto binding = engine.run("profile_binding", subject);
  for (auto row : inputs) {
    if (row.get().size() != sig.parameters.size())
      throw Error("arity", "workload row does not match parameter count");
    for (size_t i = 0; i < sig.parameters.size(); ++i)
      sig.parameters[i].validate(row.get()[i]);
  }
  auto hot = hotArgument(sig, inputs, request);
  auto baseline = measure(engine, options.runner, subject, inputs, repetitions);
  auto expected = baseline.at("result");
  baseline["source"] = subject.str();
  baseline["source_binding"] = binding.output.hex();
  baseline["proof"] = Value{};
  baseline["hot"] = Value{};
  Array observations{std::move(baseline)}, excluded;
  Value profile = Object{{"format", pgo::Format},
                         {"environment", pgo::environment(options.target, options.runner)},
                         {"subject", subject.str()},
                         {"rows", inputs.size()},
                         {"repetitions", repetitions},
                         {"workload", hash("profile-inputs/1", encode(values)).hex()}};
  auto evaluate = [&](NodeID source, const Value &hot) {
    Object observation{{"source", source.str()}, {"hot", hot}};
    try {
      if (readSignature(snapshot, source, true) != sig)
        throw Error("profile", "different signature or effects", source.str());
      if (source != subject)
        (void)library::checkResolutions(engine, options.policy, source);
      observation["source_binding"] = engine.run("profile_binding", source).output.hex();
      auto proposal =
          pgo::candidate(subject, profile, observation, snapshot.at(source).payload, sig);
      auto scratch = store.scratch(snapshot);
      Array discarded;
      add(scratch, proposal, discarded);
      Engine candidate(store, scratch.preview(), options.cache, engine.invocation());
      registerVerification(candidate, options.target, options.runner, options.solver);
      auto proof = candidate.run("profile_equivalence", subject, proposal.id.str());
      auto verdict = decode(proof.bytes);
      if (verdict.at("status") != "proven" || !proof.reusable) {
        engine.includeStatistics(candidate);
        observation["reason"] = "equivalence";
        observation["verification"] = std::move(verdict);
        excluded.emplace_back(std::move(observation));
        return;
      }
      observation["proof"] = proof.output.hex();
      observation.merge(measure(candidate, options.runner, proposal.id, inputs, repetitions));
      engine.includeStatistics(candidate);
      if (observation.at("result") != expected)
        throw Error("translation", "compiled candidate disagrees on the observed workload",
                    proposal.id.str());
      observations.emplace_back(std::move(observation));
    } catch (const Error &e) {
      if (e.code != "unsupported" && e.code != "profile" && e.code != "type" &&
          e.code != "stale_resolution" && e.code != "limit")
        throw;
      observation["reason"] = e.code;
      observation["message"] = e.what();
      excluded.emplace_back(std::move(observation));
    }
  };
  if (!hot.isNull())
    evaluate(subject, hot);
  for (auto id : candidates)
    evaluate(id, Value{});
  auto count = observations.size();
  std::get<Object>(profile.data)["measurements"] = std::move(observations);
  return {{"observation", "empirical"},
          {"profile", profile},
          {"digest", hash("profile/1", encode(profile)).hex()},
          {"excluded", std::move(excluded)},
          {"samples", count * protocol::ProfileSamples},
          {"timed_calls", count * protocol::ProfileSamples * repetitions * inputs.size()}};
}

Object apply(Store &store, Engine &engine, const SessionOptions &options, NodeID subject,
             const Value &request) {
  allowed(request, {"profile", "objective", "minimum_gain_percent", "digest"});
  auto &profile = request.at("profile");
  auto digest = hash("profile/1", encode(profile)).hex();
  if (request.find("digest") && request.at("digest") != digest)
    throw Error("profile", "input profile digest differs");
  auto objective = text(request, "objective", "latency");
  Value policy = Object{{"objective", objective},
                        {"minimum_gain_percent", number(request, "minimum_gain_percent",
                                                        objective == "latency" ? 5 : 0)}};
  auto &winner = pgo::select(profile, policy);
  if (profile.at("environment") != pgo::environment(options.target, options.runner) ||
      profile.at("subject") != subject.str())
    throw Error("stale_profile", "profile subject or environment differs", subject.str());
  auto &baseline = profile.at("measurements").array().front();
  if (engine.run("profile_binding", subject).output.hex() != baseline.at("binding"))
    throw Error("stale_profile", "baseline has changed", subject.str());
  Object result{{"entry", winner.at("id")},
                {"source", winner.at("source")},
                {"profile", digest},
                {"policy", policy},
                {"hot", winner.at("hot")},
                {"observation", "empirical"},
                {"baseline_median_ns", baseline.at("median_ns")},
                {"selected_median_ns", winner.at("median_ns")},
                {"changes", Array{}}};
  if (&winner == &baseline) {
    result["status"] = "unchanged";
    return result;
  }
  auto selected = id(winner, "source");
  if (readSignature(engine.view(), selected, true) !=
      readSignature(engine.view(), subject, true))
    throw Error("profile", "selected candidate signature differs from the baseline");
  auto &snapshot = engine.view();
  auto function = pgo::candidate(subject, profile, winner, snapshot.at(selected).payload,
                                 readSignature(snapshot, selected, true));
  if (function.id != id(winner, "id"))
    throw Error("profile", "winning function does not match the recorded derivation");
  auto manifest = pgo::resolution(profile, policy);
  auto scratch = store.scratch(snapshot);
  Array changes;
  add(scratch, function, changes);
  add(scratch, manifest, changes);
  Engine checked(store, scratch.preview(), options.cache, engine.invocation());
  registerVerification(checked, options.target, options.runner, options.solver);
  (void)library::checkResolutions(checked, options.policy, function.id);
  auto proof = checked.run("check_optimization", manifest.id);
  engine.includeStatistics(checked);
  result["manifest"] = manifest.id.str();
  result["proof"] = decode(proof.bytes);
  result["artifact"] = proof.output.hex();
  result["status"] = "optimized";
  result["changes"] = std::move(changes);
  return result;
}
} // namespace

Value optimization(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                   const Value &args, bool profile) {
  (void)packages::installed(snapshot);
  if (!options.target.isNative())
    throw Error("profile", "a native target is required");
  Engine engine(store, snapshot, options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto subject = id(args);
  (void)library::checkResolutions(engine, options.policy, subject);
  const auto &request = args.find("request") ? args.at("request") : Value(Object{});
  auto result = profile ? observe(store, engine, options, subject, request, args.at("inputs"))
                        : apply(store, engine, options, subject, request);
  result["stats"] = statistics(engine, flag(args, "verbose"));
  result["snapshot"] = snapshot.digest().hex();
  return result;
}
Value engineeringBudget(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                        const Value &args, InvocationControl control) {
  auto subject = id(args);
  (void)packages::installed(snapshot);
  (void)readSignature(snapshot, subject);
  Engine engine(store, snapshot, options.cache, control);
  registerVerification(engine, options.target, options.runner, options.solver);
  Array checks;
  bool measure = !args.find("observe") || flag(args, "observe");
  auto inspect = [&](const EngineeringBudget &rule) -> Value {
    if (measure)
      return detail::engineering::check(engine, rule);
    Object pending{{"id", rule.id.str()},
                   {"mode", rule.document.at("mode")},
                   {"rule", rule.digest().hex()},
                   {"status", "pending"},
                   {"snapshot", snapshot.digest().hex()},
                   {"reusable", false}};
    for (auto key : {"limits", "allowed_effects"})
      if (auto *field = rule.document.find(key))
        pending[key] = *field;
    return pending;
  };
  if (const auto *request = args.find("request")) {
    auto rule = EngineeringBudget::parse(*request);
    if (rule.id != subject)
      throw Error("budget", "budget subject differs", subject.str());
    checks.push_back(inspect(rule));
  } else {
    for (const auto &rule : options.policy.budgets())
      if (rule.id == subject)
        checks.push_back(inspect(rule));
  }
  return Object{{"snapshot", snapshot.digest().hex()},
                {"id", subject.str()},
                {"environment", detail::engineering::environment(
                                    options.target, options.runner, options.cache)},
                {"checks", std::move(checks)},
                {"stats", statistics(engine, flag(args, "verbose"))}};
}

namespace {
// Re-establish direct claims and original regression tests on the stable
// identity. Never relax or overwrite a check already attached to the entry.
void carryChecks(const Snapshot &snapshot, NodeID subject, NodeID entry, Array &changes) {
  for (auto key : obligationsFor(snapshot, subject)) {
    auto &source = snapshot.at(key);
    if ((source.kind != NodeKind::Contract && source.kind != NodeKind::Test) ||
        id(source.payload, "subject") != subject)
      continue;
    if (source.kind == NodeKind::Contract &&
        (source.payload.object().size() != 2 ||
         !source.payload.at("contract").at("assumptions").array().empty()))
      continue;
    auto fields = source.payload.object();
    fields["subject"] = entry.str();
    auto copy = NodeID::named("pgo/check/1/" + entry.str() + "/" + key.str() + "/" +
                              source.revision.hex());
    auto check = source.kind == NodeKind::Test ? testNode(copy, std::move(fields))
                                               : contractNode(copy, std::move(fields));
    if (auto *existing = snapshot.find(copy)) {
      if (existing->revision != check.revision)
        throw Error("conflict", "tuned regression check differs", copy.str());
      continue;
    }
    if (changes.size() >= 255)
      throw Error("limit", "tuning requires at most one batch");
    changes.emplace_back(stdlib::creation(check));
  }
}

Object cycle(Store &store, Engine &engine, const SessionOptions &options, NodeID subject,
             const Value &request) {
  allowed(request, {"windows", "profiles", "measure", "if_revision", "objective",
                    "minimum_gain_percent", "rollback"});
  auto &snapshot = engine.view();
  auto entry = pgo::tunedEntry(subject), manifestID = pgo::tuningManifest(subject);
  auto *current = snapshot.find(manifestID), *body = snapshot.find(entry);
  if (bool(current) != bool(body) || (current && !library::is(*current, library::Tuning)))
    throw Error("conflict", "tuning identity in use", entry.str());
  auto *guard = request.find("if_revision");
  if (bool(current) != bool(guard) ||
      (current && current->revision != Digest::parse(guard->string())))
    throw Error("conflict", "pin the current tuning manifest revision", manifestID.str());
  bool rollback = flag(request, "rollback");
  auto *samples = request.find("windows"), *observations = request.find("profiles");
  if (size_t(rollback) + bool(samples) + bool(observations) != 1 ||
      (!samples && request.find("measure")))
    throw Error("field", "choose windows with optional measure, profiles, or rollback");
  if (rollback &&
      (!current || request.find("objective") || request.find("minimum_gain_percent")))
    throw Error("field", "rollback needs a current manifest and no selection options");
  auto generation = current ? current->payload.at("epoch").integer() : 0;
  if (generation >= std::numeric_limits<int64_t>::max())
    throw Error("limit", "tuning epoch exhausted");
  auto binding = engine.run("profile_binding", subject).output.hex();
  auto env = pgo::environment(options.target, options.runner);
  if (rollback && (current->payload.at("source_binding") != binding ||
                   current->payload.at("environment") != env))
    throw Error("stale_profile", "baseline changed, collect new windows", subject.str());
  Array profiles, excluded;
  size_t calls = 0;
  Value policy;
  if (!rollback) {
    auto objective = text(request, "objective", "latency");
    policy = Object{{"objective", objective},
                    {"minimum_gain_percent", number(request, "minimum_gain_percent",
                                                    objective == "latency" ? 5 : 0)}};
    auto &windows = (samples ? samples : observations)->array();
    if (windows.size() < 2 || windows.size() > 4)
      throw Error("range", "expected two to four windows");
    for (auto &row : windows) {
      if (samples) {
        auto measured = observe(
            store, engine, options, subject,
            request.find("measure") ? request.at("measure") : Value(Object{}), row, true);
        profiles.push_back(measured.at("profile"));
        excluded.push_back(measured.at("excluded"));
        calls += measured.at("timed_calls").unsignedInteger();
      } else {
        auto replay = policy.object();
        replay.emplace("profile", row);
        // Replay each selected derivation, even on a split decision.
        (void)apply(store, engine, options, subject, replay);
        profiles.push_back(row);
      }
    }
  }
  Object result{{"entry", entry.str()},
                {"manifest", manifestID.str()},
                {"changes", Array{}},
                {"observation", "empirical"},
                {"timed_calls", calls},
                {"excluded", std::move(excluded)},
                {"policy", policy},
                {"profiles", profiles},
                {"previous", current ? Value(current->revision.hex()) : Value{}}};
  Value choice = Object{{"chosen", subject.str()}, {"chosen_binding", binding}};
  if (!rollback) {
    auto agreement = pgo::consensus(profiles, policy);
    if (!agreement) {
      auto incumbent = current ? entry : subject;
      (void)library::checkResolutions(engine, options.policy, incumbent);
      result["entry"] = incumbent.str();
      result["status"] = "hold";
      result["epoch"] = generation;
      result["reason"] = "windows_disagree";
      return result;
    }
    choice = std::move(*agreement);
  }
  auto chosen = id(choice, "chosen");
  if (chosen == entry)
    throw Error("profile", "a tuning entry cannot select itself", entry.str());
  (void)library::checkResolutions(engine, options.policy, chosen);
  auto sig = readSignature(snapshot, chosen, true);
  Object data{{"format", library::Tuning},
              {"source", subject.str()},
              {"chosen", chosen.str()},
              {"profiles", profiles},
              {"policy", policy},
              {"entry", entry.str()},
              {"environment", env},
              {"source_binding", binding},
              {"chosen_binding", choice.at("chosen_binding")},
              {"epoch", generation + 1},
              {"previous", result.at("previous")}};
  auto function = pgo::tunedFunction(data, snapshot.at(chosen).payload, sig);
  Array changes;
  if (!body)
    changes.push_back(stdlib::creation(function));
  else if (body->revision != function.revision)
    changes.emplace_back(Object{{"op", "graph.mutate"},
                                {"args", Object{{"id", entry.str()},
                                                {"payload", function.payload},
                                                {"if_revision", body->revision.hex()}}}});
  bool replaced = !changes.empty();
  carryChecks(snapshot, subject, entry, changes);
  auto draft = store.scratch(snapshot);
  if (!changes.empty())
    stageProposal(draft, changes);
  Engine candidate(store, draft.preview(), options.cache);
  registerVerification(candidate, options.target, options.runner, options.solver);
  auto proof = candidate.run("profile_equivalence", subject, entry.str());
  if (!proof.reusable || decode(proof.bytes).at("status") != "proven") {
    engine.includeStatistics(candidate);
    result["status"] = "unresolved";
    result["diagnostic"] = decode(proof.bytes);
    return result;
  }
  data["proof"] = proof.output.hex();
  data["binding"] = candidate.run("profile_binding", entry).output.hex();
  engine.includeStatistics(candidate);
  if (current && current->payload.at("profiles") == profiles &&
      current->payload.at("policy") == policy &&
      current->payload.at("binding") == data.at("binding") &&
      current->payload.at("proof") == data.at("proof")) {
    data["previous"] = current->payload.at("previous");
    data["epoch"] = generation;
  }
  auto manifest = library::record(manifestID, data);
  if (!current)
    changes.push_back(stdlib::creation(manifest));
  else if (current->revision != manifest.revision)
    changes.emplace_back(Object{{"op", "graph.mutate"},
                                {"args", Object{{"id", manifestID.str()},
                                                {"payload", manifest.payload},
                                                {"if_revision", current->revision.hex()}}}});
  if (!current || current->revision != manifest.revision)
    stageProposal(draft, Array{changes.back()});
  Engine checked(store, draft.preview(), options.cache);
  registerVerification(checked, options.target, options.runner, options.solver);
  auto artifact = checked.run("check_optimization", manifestID);
  auto report = verify(checked, options.policy, options.jobs);
  engine.includeStatistics(checked);
  if (!report.ok()) {
    result["status"] = "unresolved";
    result["diagnostic"] = report.value(checked);
    return result;
  }
  result["epoch"] = data.at("epoch");
  result["chosen"] = chosen.str();
  result["status"] = changes.empty() ? "unchanged"
                     : rollback      ? "rolled_back"
                     : !body         ? "created"
                     : replaced      ? "updated"
                                     : "refreshed";
  result["revision"] = manifest.revision.hex();
  result["proof"] = decode(artifact.bytes);
  result["artifact"] = artifact.output.hex();
  result["candidate"] = checked.view().digest().hex();
  result["authority"] = "specification";
  result["authorized"] = options.access == Access::Specification;
  result["body_changed"] = replaced;
  result["changes"] = std::move(changes);
  return result;
}
} // namespace

Value tuning(Store &store, const Snapshot &snapshot, const SessionOptions &options,
             const Value &args) {
  (void)packages::installed(snapshot);
  if (!options.target.isNative())
    throw Error("profile", "a native target is required");
  Engine engine(store, snapshot, options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto subject = id(args);
  (void)library::checkResolutions(engine, options.policy, subject);
  // An ID-only request uses direct regression inputs, never live arguments.
  // Leave the policy, equivalence proof, review and revision pinning intact.
  Value request = args.find("request") ? args.at("request") : Value(Object{});
  size_t examples = 0;
  if (!request.find("windows") && !request.find("profiles") && !flag(request, "rollback")) {
    auto sig = readSignature(snapshot, subject, true);
    if (sig.effects != Effects{} || !sig.capabilities.empty())
      throw Error("profile", "automatic tuning requires a pure function");
    Array windows[2];
    for (auto key : obligationsFor(snapshot, subject)) {
      auto &node = snapshot.at(key);
      if (node.kind != NodeKind::Test || !node.payload.find("expected") ||
          !node.payload.find("args") || id(node.payload, "subject") != subject)
        continue;
      windows[examples % 2].push_back(node.payload.at("args"));
      if (++examples == 64)
        break;
    }
    if (examples < 2)
      throw Error("profile", "add two direct examples or supply request.windows");
    auto fields = request.object();
    fields["windows"] = Array{std::move(windows[0]), std::move(windows[1])};
    request = std::move(fields);
  }
  auto result = cycle(store, engine, options, subject, request);
  if (examples)
    result["test_examples"] = examples;
  result["stats"] = statistics(engine, flag(args, "verbose"));
  result["snapshot"] = snapshot.digest().hex();
  return result;
}
Value evaluateExperiment(Store &store, const Snapshot &snapshot,
                         const SessionOptions &options, const EngineeringBudget &rule,
                         std::optional<NodeID> alternative, InvocationControl control) {
  auto subject = rule.id;
  Engine engine(store, snapshot, options.cache, control);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto baseline = verifyTarget(engine, subject, options.jobs, options.policy);
  Object result{
      {"status", "inconclusive"},
      {"changes", Array{}},
      {"required_review", "independent"},
      {"assumptions", Array{"pure_inline_workload", "pinned_runtime", "observed_timing"}},
      {"baseline", baseline.value(engine, true)}};
  if (!baseline.ok() || std::ranges::none_of(baseline.evidence, [](const auto &record) {
        return record.kind == NodeKind::Test && record.status == Status::Passed;
      })) {
    result["reason"] = "baseline_tests_required";
    return result;
  }
  auto signature = readSignature(snapshot, subject);
  if (!options.target.isNative() || signature.effects != Effects{} ||
      !signature.capabilities.empty() || signature.hasCollections()) {
    result["reason"] = "requires_pure_inline_workload";
    return result;
  }
  const auto &rows = rule.document.at("workload").at("rows");
  Object request{{"specialize", !alternative.has_value()}};
  if (alternative)
    request["candidates"] = Array{alternative->str()};
  Object selection{{"objective", "latency"}, {"minimum_gain_percent", 10}};
  auto first = observe(store, engine, options, subject, request, rows);
  control.check();
  auto second = observe(store, engine, options, subject, request, rows);
  control.check();
  const auto &before = first.at("profile");
  const auto &confirm = second.at("profile");
  const auto &winner = pgo::select(before, selection);
  const auto &repeat = pgo::select(confirm, selection);
  result["observations"] = Array{first, second};
  result["selection"] = selection;
  Array variability;
  for (const auto *window : {&before, &confirm}) {
    Array ranges;
    for (const auto &row : window->at("measurements").array()) {
      const auto &samples = row.at("samples_ns").array();
      auto count = [](const Value &value) { return value.unsignedInteger(); };
      auto [minimum, maximum] = std::ranges::minmax_element(samples, {}, count);
      ranges.emplace_back(Object{{"id", row.at("id")},
                                 {"min_ns", *minimum},
                                 {"max_ns", *maximum},
                                 {"spread_ns", count(*maximum) - count(*minimum)}});
    }
    variability.emplace_back(std::move(ranges));
  }
  result["variability"] = std::move(variability);
  if (winner.at("id") != repeat.at("id")) {
    result["reason"] = "independent_windows_disagree";
    return result;
  }
  if (winner.at("id") == subject.str()) {
    bool tried =
        !first.at("excluded").array().empty() || !second.at("excluded").array().empty();
    result["status"] = tried ? "inconclusive" : "declined";
    result["reason"] = tried ? "candidate_excluded" : "minimum_gain_unmet";
    return result;
  }
  auto lowerBaseline =
      std::min(before.at("measurements").array().front().at("median_ns").unsignedInteger(),
               confirm.at("measurements").array().front().at("median_ns").unsignedInteger());
  auto upperCandidate = std::max(winner.at("median_ns").unsignedInteger(),
                                 repeat.at("median_ns").unsignedInteger());
  if (100 * upperCandidate > 90 * lowerBaseline) {
    result["reason"] = "windows_overlap";
    return result;
  }
  selection["profile"] = before;
  selection["digest"] = first.at("digest");
  auto selected = apply(store, engine, options, subject, selection);
  auto entry = id(selected, "entry");
  auto changes = selected.at("changes").array();
  carryChecks(snapshot, subject, entry, changes);
  auto draft = store.scratch(snapshot);
  stageProposal(draft, changes);
  Engine checked(store, draft.preview(), options.cache, control);
  registerVerification(checked, options.target, options.runner, options.solver);
  auto tests = verifyTarget(checked, entry, options.jobs, options.policy);
  result["candidate"] = entry.str();
  result["candidate_tests"] = tests.value(checked, true);
  if (!tests.ok() || std::ranges::none_of(tests.evidence, [](const auto &record) {
        return record.kind == NodeKind::Test && record.status == Status::Passed;
      })) {
    result["reason"] = "candidate_tests_required";
    return result;
  }
  auto proposedRule = rule.document.object();
  proposedRule["id"] = entry.str();
  auto budget = detail::engineering::check(checked, EngineeringBudget::parse(proposedRule));
  control.check();
  result["candidate_budget"] = budget;
  if (budget.at("status") != "passed") {
    result["reason"] = "candidate_budget_unsatisfied";
    return result;
  }
  result["status"] = "proposed";
  result["reason"] = "checked_improvement";
  result["proof"] = selected.at("proof");
  result["changes"] = std::move(changes);
  return result;
}
} // namespace graphc::api
