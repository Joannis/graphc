#include "../Verification/Optimization.h"
#include "Library.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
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
               const Value &request, const Value &values) {
  allowed(request,
          {"candidates", "specialize", "minimum_percent", "argument", "repetitions"});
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
  if (auto *list = request.find("candidates")) {
    if (list->array().size() > pgo::MaxAlternatives)
      throw Error("limit", "expected at most four alternatives");
    for (auto &item : list->array()) {
      auto candidate = NodeID::parse(item.string());
      if (!seen.insert(candidate).second)
        throw Error("profile", "duplicate source or alternative", candidate.str());
      candidates.push_back(candidate);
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
      Engine candidate(store, scratch.preview(), options.cache);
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
  Engine checked(store, scratch.preview(), options.cache);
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
} // namespace graphc::api
