#include "Experiment.h"
#include "../Verification/Engineering.h"
#include "Internal.h"
#include "graphc/Graph/Journal.h"
#include <algorithm>
#include <condition_variable>
#include <thread>

namespace graphc::api {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto Format = "graphc.experiment/1";

std::string stream(Digest attempt) { return "optimization:" + attempt.hex(); }

const EngineeringBudget &reviewedBudget(const SessionOptions &options, NodeID subject,
                                        Digest budget) {
  for (const auto &rule : options.policy.budgets())
    if (rule.id == subject && rule.digest() == budget && rule.document.find("workload"))
      return rule;
  throw Error("experiment_policy", "select a reviewed workload budget for this function",
              subject.str());
}

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// Permit a single active advance across connections sharing the journal.
class ExperimentSlot {
public:
  explicit ExperimentSlot(Journal &journal) : journal(journal) {}
  ExperimentSlot(const ExperimentSlot &) = delete;
  ExperimentSlot &operator=(const ExperimentSlot &) = delete;

  bool reserve(Digest attempt, int64_t expiry) {
    auto current = journal.head(Key);
    if (current && current->payload.at("expires_ms").integer() > nowMs())
      return false;
    try {
      lease = journal.publish(Key, current ? std::optional(current->digest) : std::nullopt,
                              Object{{"attempt", attempt.hex()}, {"expires_ms", expiry}});
    } catch (const Error &error) {
      if (error.code == "conflict")
        return false;
      throw;
    }
    return true;
  }

  ~ExperimentSlot() {
    if (!lease)
      return;
    try {
      journal.publish(Key, lease, Object{{"expires_ms", 0}});
    } catch (const Error &) {
      // An expired lease may have been replaced by another worker.
    }
  }

private:
  static constexpr std::string_view Key = "optimization.scheduler:1";
  Journal &journal;
  std::optional<Digest> lease;
};

Value receipt(const Journal::Record &record, std::string_view key, bool reused = false) {
  auto result = record.payload.object();
  const auto attempt = Digest::parse(result.at("attempt").string());
  if (result.at("format") != Format || stream(attempt) != key ||
      hash(Format, encode(result.at("binding"))) != attempt)
    throw Error("experiment", "experiment identity mismatch");
  result.erase("expires_ms");
  result["generation"] = record.serial;
  result["reused"] = reused;
  return result;
}

Value update(Journal &journal, std::string_view key, std::optional<Digest> previous,
             Object fields, bool reusedOnConflict = true) {
  try {
    journal.publish(key, previous, std::move(fields));
  } catch (const Error &error) {
    if (error.code != "conflict" || !reusedOnConflict)
      throw;
    if (auto actual = journal.head(key))
      return receipt(*actual, key, true);
    throw;
  }
  return receipt(*journal.head(key), key);
}

Value identity(Store &store, const Snapshot &snapshot, const SessionOptions &options,
               const EngineeringBudget &rule, const Value &candidate, size_t milliseconds) {
  Engine engine(store, snapshot, CacheMode::Inspect);
  auto solver = options.solver;
  solver.timeoutMs = std::min(solver.timeoutMs, 250U);
  registerVerification(engine, options.target, options.runner, solver);
  Object recipes;
  for (auto query : {"profile_equivalence", "run_test", "engineering_budget"}) {
    auto recipe = engine.explain(query, rule.id);
    recipes[query] = Object{{"version", recipe.version}, {"environment", recipe.environment}};
  }
  return Object{{"commit", snapshot.id()},
                {"snapshot", snapshot.digest().hex()},
                {"id", rule.id.str()},
                {"budget_id", rule.digest().hex()},
                {"policy", hash("experiment-policy/1", encode(options.policy.value())).hex()},
                {"environment", detail::engineering::environment(
                                    options.target, options.runner, options.cache)},
                {"solver", Object{{"time", options.solver.timeoutMs},
                                  {"resource_limit", options.solver.resourceLimit}}},
                {"recipes", std::move(recipes)},
                {"candidate", candidate},
                {"timeout_ms", milliseconds}};
}

bool terminal(std::string_view status) {
  return status == "cancelled" || status == "declined" || status == "inconclusive" ||
         status == "proposed";
}
} // namespace

Value engineeringExperiment(Store &store, const SessionOptions &options, const Value &args,
                            const std::atomic<bool> *cancel, Clock::time_point deadline) {
  if (!options.experimentStore.is_absolute())
    throw Error("experiment_disabled",
                "the launcher must configure an absolute experiment journal");
  Journal journal(options.experimentStore.string());
  const auto &action = args.at("action").string();
  if (action == "start") {
    if (args.find("attempt"))
      throw Error("field", "start determines the attempt identity");
    auto snapshot = store.snapshot(args.at("snapshot").integer());
    auto subject = id(args);
    auto &rule =
        reviewedBudget(options, subject, Digest::parse(args.at("budget_id").string()));
    (void)readSignature(snapshot, subject);
    if (rule.document.at("environment") !=
        detail::engineering::environment(options.target, options.runner, options.cache))
      throw Error("experiment_policy", "the reviewed budget has a different environment",
                  subject.str());
    if (rule.document.at("workload").find("input"))
      throw Error("experiment_policy", "optimization requires pure inline workloads",
                  subject.str());
    Value candidate;
    if (args.find("candidate")) {
      auto alternative = id(args, "candidate");
      if (alternative == subject)
        throw Error("experiment", "a candidate must differ from the baseline", subject.str());
      (void)readSignature(snapshot, alternative);
      candidate = alternative.str();
    }
    auto limit = args.find("timeout_ms") ? args.at("timeout_ms").unsignedInteger() : 3000;
    if (limit < 100 || limit > 10000)
      throw Error("limit", "expected timeout_ms in 100..10000");
    auto binding = identity(store, snapshot, options, rule, candidate, limit);
    auto attempt = hash(Format, encode(binding));
    auto key = stream(attempt);
    if (auto existing = journal.head(key))
      return receipt(*existing, key, true);
    return update(journal, key, {},
                  {{"format", Format},
                   {"attempt", attempt.hex()},
                   {"binding", std::move(binding)},
                   {"status", "pending"},
                   {"changes", Array{}}});
  }
  if (args.find("id") || args.find("snapshot") || args.find("budget_id") ||
      args.find("candidate") || args.find("timeout_ms"))
    throw Error("field", "only start accepts optimization inputs");
  auto attempt = Digest::parse(args.at("attempt").string());
  auto key = stream(attempt);
  auto record = journal.head(key);
  if (!record)
    throw Error("experiment", "unknown experiment attempt");
  auto fields = record->payload.object();
  const auto &binding = fields.at("binding");
  if (fields.at("format") != Format || fields.at("attempt") != attempt.hex() ||
      hash(Format, encode(binding)) != attempt)
    throw Error("experiment", "experiment identity mismatch");
  const auto status = fields.at("status").string();
  if (action == "status")
    return receipt(*record, key);
  if (action == "pause" || action == "resume" || action == "cancel") {
    if (terminal(status) || (action == "resume" && status != "paused") ||
        (action == "pause" && status == "paused"))
      return receipt(*record, key, true);
    fields.erase("expires_ms");
    fields["status"] = action == "pause"    ? "paused"
                       : action == "resume" ? "pending"
                                            : "cancelled";
    return update(journal, key, record->digest, std::move(fields));
  }
  if (action != "advance")
    throw Error("experiment", "expected start, status, advance, pause, resume or cancel");
  if (terminal(status) || status == "paused" ||
      (status == "running" && fields.at("expires_ms").integer() > nowMs()))
    return receipt(*record, key, true);
  auto snapshot = store.snapshot(binding.at("commit").integer());
  auto subject = id(binding);
  auto &rule =
      reviewedBudget(options, subject, Digest::parse(binding.at("budget_id").string()));
  const auto milliseconds = binding.at("timeout_ms").unsignedInteger();
  if (binding !=
      identity(store, snapshot, options, rule, binding.at("candidate"), milliseconds))
    throw Error("stale_experiment", "experiment snapshot, policy or environment changed");
  std::optional<NodeID> alternative;
  if (!binding.at("candidate").isNull())
    alternative = id(binding, "candidate");
  const auto expiry =
      std::min(deadline, Clock::now() + std::chrono::milliseconds(milliseconds));
  InvocationControl{cancel, expiry}.check();
  const auto expires = nowMs() + static_cast<int64_t>(milliseconds) + 1000;
  ExperimentSlot slot(journal);
  if (!slot.reserve(attempt, expires)) {
    auto busy = receipt(*journal.head(key), key, true).object();
    busy["reason"] = "idle_budget_occupied";
    return busy;
  }
  fields["status"] = "running";
  fields["expires_ms"] = expires;
  Digest claim;
  try {
    claim = journal.publish(key, record->digest, fields);
  } catch (const Error &error) {
    if (error.code == "conflict")
      return receipt(*journal.head(key), key, true);
    throw;
  }
  std::atomic<bool> interrupted{false};
  std::condition_variable_any wake;
  std::mutex waitMutex;
  std::jthread watch([&](std::stop_token stop) {
    std::unique_lock lock(waitMutex);
    while (!stop.stop_requested()) {
      try {
        if ((cancel && cancel->load(std::memory_order_relaxed)) ||
            !journal.current(key, claim)) {
          interrupted.store(true, std::memory_order_relaxed);
          return;
        }
      } catch (const Error &) {
        interrupted.store(true, std::memory_order_relaxed);
        return;
      }
      wake.wait_for(lock, stop, std::chrono::milliseconds(25), [] { return false; });
    }
  });
  InvocationControl control{&interrupted, expiry};
  auto bounded = options;
  bounded.jobs = 1;
  bounded.solver.timeoutMs = std::min(options.solver.timeoutMs, 250U);
  fields.erase("expires_ms");
  try {
    auto outcome = evaluateExperiment(store, snapshot, bounded, rule, alternative, control);
    control.check();
    InvocationControl{cancel, expiry}.check();
    fields["status"] = outcome.at("status");
    fields["changes"] = outcome.at("changes");
    auto evidence = outcome.object();
    evidence.erase("changes");
    fields["evidence"] = std::move(evidence);
    if (encode(fields).size() > 900 * 1024)
      throw Error("limit", "experiment report exceeds 900 KiB");
  } catch (const Error &error) {
    fields["status"] = error.code == "cancelled" ? "cancelled" : "inconclusive";
    fields["changes"] = Array{};
    fields["evidence"] =
        Object{{"status", fields.at("status")}, {"diagnostic", diagnostic(error)}};
  }
  auto final = update(journal, key, claim, std::move(fields));
  InvocationControl{cancel, deadline}.check();
  return final;
}
} // namespace graphc::api
