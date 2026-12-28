#pragma once

#include "graphc/API/JSON.h"
#include "graphc/Graph/Store.h"
#include "graphc/Semantics/Function.h"
#include <atomic>

namespace graphc {
// One outstanding burst of adjacent calls with exactly the same arguments.
// The input thread holds a weak reference. All report access is on the ordered
// worker, which can retain at most one completed cohort's report at a time.
class VerificationCohorts {
public:
  struct Cohort {
    explicit Cohort(std::string key) : key(std::move(key)) {}
    const std::string key;
    std::atomic<bool> open{true};
    std::optional<Value> completed;
  };

  std::shared_ptr<Cohort> join(std::string key) {
    if (key.empty() || key.size() > 4096) {
      previous.reset();
      return {};
    }
    if (auto cohort = previous.lock(); cohort && cohort->key == key && cohort->open)
      return cohort;
    auto cohort = std::make_shared<Cohort>(std::move(key));
    previous = cohort;
    return cohort;
  }

  static void finish(const std::shared_ptr<Cohort> &cohort, const Value &result,
                     Store &store, SnapshotID pin, bool cancelled) {
    if (!cohort->open.exchange(false) || cohort.use_count() == 1 || cancelled)
      return;
    // Coalescing is an optimization. If eligibility cannot be established,
    // every follower independently executes its own normal verification.
    try {
      if (!result.at("ok").boolean() || result.at("stats").at("external_calls").integer() ||
          result.at("stats").at("external_replayed").integer() ||
          json(result).size() > 256 * 1024 || !pure(store.snapshot(pin)))
        return;
      Object shared = result.object();
      Object stats;
      for (const auto &[name, value] : result.at("stats").object())
        stats[name] = name == "queries" ? Value(Object{}) : Value(0);
      stats["coalesced_verification"] = 1;
      shared["stats"] = std::move(stats);
      cohort->completed = std::move(shared);
    } catch (const Error &) {
    }
  }

private:
  static bool pure(const Snapshot &snapshot) {
    if (!snapshot.select({NodeKind::External, NodeKind::Effect, NodeKind::Operation}).empty())
      return false;
    for (auto id : snapshot.select({NodeKind::Function, NodeKind::Test})) {
      const auto &node = snapshot.at(id);
      if (node.kind == NodeKind::Test) {
        if (node.payload.find("replay"))
          return false;
      } else if (node.payload.find("capabilities") ||
                 Effects::parse(node.payload.at("effects")) != Effects{}) {
        return false;
      }
    }
    return true;
  }

  std::weak_ptr<Cohort> previous;
};
} // namespace graphc
