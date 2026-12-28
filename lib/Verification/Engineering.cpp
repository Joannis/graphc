#include "Engineering.h"
#include <algorithm>
#include <chrono>
#include <thread>

namespace graphc {
namespace {
constexpr std::string_view EvidenceFormat = "graphc.engineering-evidence/1";
constexpr size_t MaxRuleBytes = 128 * 1024;
constexpr std::string_view Scope = "isolated_worker_roundtrip/1";

void require(bool ok, std::string message) {
  if (!ok)
    throw Error("budget", std::move(message));
}

void fields(const Value &object, std::initializer_list<std::string_view> names) {
  for (const auto &[key, value] : object.object())
    require(std::ranges::find(names, key) != names.end(), "unknown budget field " + key);
}

Object metric(std::string_view status, Value value, std::string_view unit, Value threshold,
              std::string_view kind) {
  return {{"status", status},
          {"value", std::move(value)},
          {"unit", unit},
          {"threshold", std::move(threshold)},
          {"kind", kind}};
}

std::string_view timingVerdict(uint64_t value, uint64_t bound, unsigned tolerance,
                               bool lowerBound) {
  // Byte input and case counts cap observations well below 10^16. The
  // parser applies the same cap to bounds, so every product fits uint64_t.
  const auto observed = value * 100;
  const auto lower = bound * (100 - tolerance);
  const auto upper = bound * (100 + tolerance);
  if (lowerBound) {
    if (observed >= upper)
      return "passed";
    return observed < lower ? "failed" : "unknown";
  }
  if (observed <= lower)
    return "passed";
  return observed > upper ? "failed" : "unknown";
}

Value measure(Context &ctx, const EngineeringBudget &rule, const Runner &runner, bool native,
              const Value &environment) {
  ctx.nonReusable();
  auto sig = Function::deserialize(ctx.query("type_check", rule.id)).sig;
  Value effects = sig.effects.value();
  for (const auto &[capability, signature] : sig.capabilities)
    std::get<Array>(effects.data).emplace_back("external:" + capability);
  const auto &contract = rule.document;
  auto *workload = contract.find("workload");
  Object metrics;
  Object report{{"format", EvidenceFormat},
                {"id", rule.id.str()},
                {"rule", rule.digest().hex()},
                {"mode", contract.at("mode")},
                {"binding", ctx.resolved(rule.id).hex()},
                {"environment", environment},
                {"status", "passed"},
                {"reusable", false}};
  auto setStatus = [&](std::string_view status) {
    if (status == "failed" || report.at("status") == "passed")
      report["status"] = status;
  };
  if (const auto *allowed = contract.find("allowed_effects")) {
    Array violations;
    for (const auto &effect : effects.array())
      if (!std::ranges::binary_search(allowed->array(), effect.string(), {},
                                      [](const Value &value) { return value.string(); }))
        violations.push_back(effect);
    if (!violations.empty())
      setStatus("failed");
    metrics["effects"] = Object{{"status", violations.empty() ? "passed" : "failed"},
                                {"kind", "statically_checked"},
                                {"value", effects},
                                {"violations", std::move(violations)}};
  }
  if (!workload || report.at("status") == "failed") {
    report["metrics"] = std::move(metrics);
    return report;
  }
  report["workload"] = hash("engineering-workload/1", encode(*workload)).hex();
  auto unavailable = [&](std::string_view status, std::string_view reason) -> Value {
    report["status"] = status;
    report["reason"] = reason;
    report["metrics"] = metrics;
    return report;
  };
  if (contract.at("environment") != environment)
    return unavailable("stale", "environment_changed");
  if (!native || !sig.capabilities.empty())
    return unavailable("unknown", "requires_native_worker_without_external_calls");
  std::optional<Input> input;
  if (const auto *bytes = workload->find("input"))
    input = Input::parse(*bytes);
  if (sig.effects.input != input.has_value())
    return unavailable("unknown", "workload_input_effect_mismatch");
  std::vector<Array> rows;
  for (const auto &row : workload->at("rows").array()) {
    sig.validate(row.array());
    rows.push_back(row.array());
  }
  auto isolated = runner;
  isolated.timeout = std::min(isolated.timeout, std::chrono::milliseconds(1000));
  auto sampleCount = workload->at("samples").unsignedInteger();
  std::vector<uint64_t> durations;
  uint64_t peak = 0, allocations = 0;
  std::optional<Digest> initial;
  bool deterministic = true;
  using Clock = std::chrono::steady_clock;
  auto deadline = Clock::now() + std::chrono::seconds(3);
  auto sample = [&](bool warmup) {
    if (Clock::now() >= deadline)
      throw Error("timeout", "engineering measurement budget elapsed", rule.id.str());
    std::vector<std::string> bytes;
    std::vector<MemoryReport> memory;
    auto start = Clock::now();
    auto result =
        isolated.executeMany(ctx, rule.id, rows, input ? &*input : nullptr,
                             sig.effects.output ? &bytes : nullptr, nullptr, &memory);
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
    ctx.event("jit_link");
    if (Clock::now() >= deadline)
      throw Error("timeout", "engineering measurement budget elapsed", rule.id.str());
    if (warmup)
      return;
    durations.push_back(std::max<int64_t>(1, elapsed.count()));
    Array outputs;
    for (const auto &output : bytes)
      outputs.emplace_back(hash("output-bytes", output).hex());
    auto resultDigest =
        hash("engineering-outputs/1", encode(Array{std::move(result), std::move(outputs)}));
    deterministic &= !initial || *initial == resultDigest;
    if (!initial)
      initial = resultDigest;
    if (sig.effects.memory && memory.size() != rows.size())
      throw Error("worker", "incomplete arena measurements", rule.id.str());
    for (auto observation : memory) {
      peak = std::max<uint64_t>(peak, observation.peak);
      allocations = std::max<uint64_t>(allocations, observation.allocations);
    }
  };
  sample(true);
  for (size_t i = 0; i < sampleCount; ++i)
    sample(false);
  Array raw;
  for (auto duration : durations)
    raw.emplace_back(duration);
  std::sort(durations.begin(), durations.end());
  auto median = durations.at(durations.size() / 2);
  auto latency = (median + rows.size() - 1) / rows.size();
  auto throughput =
      input ? input->bytes().size() * rows.size() * 1'000'000'000ULL / median : 0;
  auto tolerance = contract.find("tolerance_percent")
                       ? contract.at("tolerance_percent").unsignedInteger()
                       : 0;
  for (const auto &[name, value] : contract.at("limits").object()) {
    Object item;
    if (name == "deterministic") {
      item = metric(deterministic ? "passed" : "failed", deterministic, "boolean", value,
                    "observed");
    } else if (name == "peak_arena_bytes" || name == "arena_allocations") {
      auto observed = name == "peak_arena_bytes" ? peak : allocations;
      item = metric(observed <= value.unsignedInteger() ? "passed" : "failed", observed,
                    name == "peak_arena_bytes" ? "bytes" : "allocations", value,
                    sig.effects.memory ? "observed" : "statically_checked");
    } else if (name == "latency_ns") {
      item = metric(timingVerdict(latency, value.unsignedInteger(), tolerance, false),
                    latency, "ns/case", value, "observed");
    } else if (!input || input->bytes().empty()) {
      item = metric("unknown", {}, "bytes/s", value, "unsupported");
    } else {
      item = metric(timingVerdict(throughput, value.unsignedInteger(), tolerance, true),
                    static_cast<uint64_t>(throughput), "bytes/s", value, "observed");
    }
    setStatus(item.at("status").string());
    metrics[name] = std::move(item);
  }
  report["metrics"] = std::move(metrics);
  report["samples_ns"] = std::move(raw);
  report["sample_count"] = sampleCount;
  report["rows"] = rows.size();
  report["observed"] =
      Object{{"latency_ns", latency},
             {"throughput_bytes_per_s", input && !input->bytes().empty()
                                            ? Value(static_cast<uint64_t>(throughput))
                                            : Value{}}};
  report["result"] = initial->hex();
  report["aggregation"] = "upper_median";
  return report;
}
} // namespace

EngineeringBudget EngineeringBudget::parse(const Value &value) {
  fields(value, {"format", "id", "mode", "allowed_effects", "environment", "workload",
                 "limits", "tolerance_percent"});
  require(value.at("format") == Format, "unsupported engineering budget format");
  auto id = NodeID::parse(value.at("id").string());
  require(encode(value).size() <= MaxRuleBytes, "engineering budget exceeds 128 KiB");
  const auto &mode = value.at("mode").string();
  require(mode == "required" || mode == "advisory", "expected required or advisory mode");
  const auto *effects = value.find("allowed_effects");
  if (effects) {
    require(effects->array().size() <= MaxCapabilities + 3, "too many allowed effects");
    std::string_view previous;
    for (const auto &item : effects->array()) {
      const auto &effect = item.string();
      require(effect == "input" || effect == "memory" || effect == "output" ||
                  (effect.starts_with("external:") && validCapability(effect.substr(9))),
              "invalid allowed effect " + effect);
      require(previous < effect, "allowed effects must be sorted and unique");
      previous = effect;
    }
  }
  const auto *workload = value.find("workload");
  const auto *limits = value.find("limits");
  const auto *environment = value.find("environment");
  require(effects || limits, "a budget requires allowed_effects or limits");
  require(bool(workload) == bool(limits) && bool(environment) == bool(limits),
          "measured limits require both a workload and an environment");
  if (const auto *tolerance = value.find("tolerance_percent"))
    require(limits && tolerance->unsignedInteger() <= 25,
            "expected tolerance_percent in 0..25");
  if (workload) {
    fields(*workload, {"rows", "input", "samples"});
    const auto &rows = workload->at("rows").array();
    require(!rows.empty() && rows.size() <= 32, "expected 1..32 workload rows");
    for (const auto &row : rows)
      require(row.array().size() <= MaxParameters, "too many workload arguments");
    auto count = workload->at("samples").unsignedInteger();
    require(count >= 2 && count <= 9, "expected 2..9 samples");
    if (const auto *input = workload->find("input"))
      (void)Input::parse(*input);
    require(!limits->object().empty(), "expected a nonempty limits object");
    fields(*limits, {"peak_arena_bytes", "arena_allocations", "latency_ns",
                     "throughput_bytes_per_s", "deterministic"});
    for (const auto &[key, bound] : limits->object()) {
      if (key == "deterministic") {
        require(bound.boolean(), "deterministic must be true");
      } else {
        require(bound.unsignedInteger() <= 10'000'000'000'000'000ULL,
                "budget limit exceeds 10^16");
      }
    }
    fields(*environment,
           {"target", "runtime", "processor", "logical_cpus", "cache", "scope"});
    (void)environment->at("target").object();
    (void)environment->at("runtime").object();
    (void)environment->at("processor").string();
    (void)environment->at("logical_cpus").unsignedInteger();
    (void)environment->at("scope").string();
    (void)environment->at("cache").string();
  }
  auto canonical = value.object();
  if (workload && workload->find("input")) {
    auto fields = workload->object();
    fields["input"] = Input::parse(workload->at("input")).value();
    canonical["workload"] = std::move(fields);
  }
  return {id, std::move(canonical)};
}

Digest EngineeringBudget::digest() const { return hash(Format, encode(document)); }

Value detail::engineering::environment(const Target &target, const Runner &runner,
                                       CacheMode cache) {
  static const auto processor = Runner::processor();
  static const auto concurrency = std::thread::hardware_concurrency();
  auto cacheSetting = cache == CacheMode::Persistent ? "persistent"
                      : cache == CacheMode::Disabled ? "disabled"
                                                     : "readonly";
  return Object{{"target", target.identity()}, {"runtime", runner.identity()},
                {"processor", processor},      {"logical_cpus", concurrency},
                {"cache", cacheSetting},       {"scope", Scope}};
}

void detail::engineering::registerQueries(Engine &engine, const Target &target,
                                          const Runner &runner) {
  auto selected = environment(target, runner, engine.cacheMode());
  engine.define("engineering_budget", "1", selected,
                [runner, native = target.isNative(), selected](Context &ctx, NodeID id,
                                                               const Value &parameters) {
                  auto rule = EngineeringBudget::parse(parameters);
                  require(rule.id == id, "budget subject differs");
                  return encode(measure(ctx, rule, runner, native, selected));
                });
}

Value detail::engineering::check(Engine &engine, const EngineeringBudget &rule) {
  Object fields;
  try {
    const auto result = engine.run("engineering_budget", rule.id, rule.document);
    fields = decode(result.bytes).object();
    fields["key"] =
        hash("engineering-check/1", result.identity.hex() + result.inputs.hex()).hex();
  } catch (const Error &error) {
    fields = {{"format", EvidenceFormat},
              {"id", rule.id.str()},
              {"rule", rule.digest().hex()},
              {"mode", rule.document.at("mode")},
              {"status", "unknown"},
              {"reusable", false},
              {"diagnostic", diagnostic(error)}};
  }
  fields["snapshot"] = engine.view().digest().hex();
  return fields;
}
} // namespace graphc
