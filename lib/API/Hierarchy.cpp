#include "Composition.h"
#include <algorithm>

namespace graphc::api::stdlib {
namespace {
constexpr size_t MaxGoals = 12, MaxCalls = 64;
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("hierarchy", std::move(message));
}

// Check the whole dependency graph before solving any goal. A name is a
// lexical reference inside this request, not part of a capability identity.
struct Order {
  const Object &tasks;
  std::set<std::string> active;
  std::map<std::string, unsigned> heights;
  std::vector<std::string> sequence;
  size_t calls = 0;

  unsigned visit(const Value &plan, unsigned depth) {
    unsigned height = 0;
    require(depth <= 8, "subgoal nesting exceeds eight levels");
    if (auto *steps = plan.find("steps")) {
      require(steps->array().size() <= 8, "expected up to eight calls per goal");
      calls += steps->array().size();
      require(calls <= MaxCalls, "explicit schedule exceeds 64 calls");
      for (auto &step : steps->array()) {
        auto *goal = step.find("goal");
        if (!goal)
          continue;
        auto name = goal->string();
        require(!step.find("id") && !step.find("subplan") && !step.find("generic") &&
                    !step.find("capability"),
                "a goal is the only selector for its step");
        require(tasks.contains(name), "undeclared subgoal " + name);
        if (!heights.contains(name)) {
          require(active.insert(name).second, "cyclic subgoal " + name);
          auto child = visit(tasks.at(name), depth + 1);
          active.erase(name);
          heights.emplace(name, child);
          sequence.push_back(name);
        }
        height = std::max(height, 1 + heights.at(name));
        require(height + depth <= 8, "subgoal nesting exceeds eight levels");
      }
    }
    return height;
  }

  explicit Order(const Value &request) : tasks(request.at("goals").object()) {
    require(!tasks.empty() && tasks.size() <= MaxGoals, "expected 1..12 subgoals");
    require(request.find("steps"), "expected a root schedule");
    for (auto &[label, task] : tasks) {
      require(Type::validLabel(label), "expected a valid subgoal label");
      require(!task.find("goals") && !task.find("partition") && !task.find("resolution") &&
                  !task.find("entry"),
              "define goals once and derive their identities");
      require(task.find("test") && task.at("test").find("args") &&
                  task.at("test").find("expected"),
              "each subgoal needs a unit example");
    }
    visit(request, 0);
    require(sequence.size() == tasks.size(), "unreachable subgoal");
  }
};

struct Hierarchy {
  Catalog &parent;
  Transaction scratch;
  Array changes;
  Object solutions;
  size_t calls = 0;

  explicit Hierarchy(Catalog &parent)
      : parent(parent), scratch(parent.store.scratch(parent.engine.view())) {}

  void stage(const Value &batch) {
    auto &nodes = batch.array();
    if (nodes.empty())
      return;
    require(changes.size() + nodes.size() <= 256, "hierarchy exceeds one graph batch");
    stageSources(scratch, Object{{"changes", nodes}, {"refs", Object{}}});
    changes.insert(changes.end(), nodes.begin(), nodes.end());
  }

  Value connect(const Value &goal, const Value &root, bool child) {
    auto fields = goal.object();
    fields.erase("goals");
    if (child) {
      // A subgoal cannot select a different deployment environment or
      // weaken the parent's applicable hard requirements for leaf calls.
      for (auto key : {"target", "features", "constraints", "memory_bytes", "evidence",
                       "evidence_policy"}) {
        if (auto *item = root.find(key)) {
          auto [it, added] = fields.emplace(key, *item);
          require(added || it->second == *item,
                  std::string("conflicting inherited requirement: ") + key);
        }
      }
    }
    if (auto it = fields.find("steps"); it != fields.end()) {
      Array wired;
      for (auto &step : it->second.array()) {
        auto call = step.object();
        if (auto *label = step.find("goal")) {
          auto &solution = solutions.at(label->string());
          call.erase("goal");
          call["id"] = solution.at("implementation");
          call["subplan"] = solution.at("resolution");
          // Pin the reviewed example too, even if the global policy
          // only requires proof. The example is not a theorem premise.
          auto &evidence = call.try_emplace("evidence", Array{}).first->second;
          if (std::ranges::find(evidence.array(), Value("unit")) == evidence.array().end())
            std::get<Array>(evidence.data).emplace_back("unit");
        }
        wired.emplace_back(std::move(call));
      }
      it->second = std::move(wired);
    }
    fields.try_emplace("effects", Array{});
    auto request = normalize(fields, "compose");
    auto target = targetFor(parent.options.target, request);
    require(target && target->isNative() && *target == parent.options.target,
            "subgoal unit evidence requires the launcher's native target");
    require(!request.find("resolution") && !request.find("recovery") &&
                !request.find("result_step") && request.at("effects").array().empty(),
            "hierarchical plans require pure value calls and the final result");
    require(request.find("ensures") || request.find("properties"),
            "each goal needs an explicit result guarantee");
    return request;
  }

  Object solve(const Value &request) {
    Catalog planner(parent.store, parent.options, scratch.preview(), &scratch);
    auto result = planner.specialize("compose", Object{}, request).object();
    parent.engine.includeStatistics(planner.engine);
    if (result.at("status") != "compatible" || !result.at("obligations").array().empty())
      return result;
    require(result.at("compatibility_scope") == "checked_contract",
            "expected a checked result law");
    calls += result.at("steps").array().size();
    require(calls <= MaxCalls, "resolved schedule exceeds 64 calls");
    stage(result.at("changes"));
    return result;
  }

  Object run(const Value &root) {
    Order order(root);
    for (auto &name : order.sequence) {
      auto subgoal = connect(order.tasks.at(name), root, true);
      auto result = solve(subgoal);
      if (result.at("status") != "compatible" || !result.at("obligations").array().empty())
        return blocked("unresolved_subgoal",
                       Object{{"goal", name}, {"obligations", result.at("obligations")}},
                       result.at("status") == "incompatible" ? "incompatible" : "unknown");
      auto &manifest = result.at("resolution");
      auto &entry = result.at("entry");
      auto key = "subplan.g" + hash("subplan/1", entry.string()).hex().substr(0, 30);
      auto &evidence = result.at("evidence").array();
      require(evidence.size() == 2, "subgoal requires a theorem and a unit test");
      auto test = evidence.back().at("obligation");
      // Use the ordinary promotion gate, including the launcher's
      // verification policy and protection of existing specifications.
      Catalog checked(parent.store, parent.options, scratch.preview(), &scratch);
      auto proposal = checked.propose(
          Object{{"subject", entry},
                 {"tests", Array{test}},
                 {"contract", evidence.front().at("obligation")},
                 {"description",
                  Object{{"key", key},
                         {"strategy", "composition"},
                         {"description", "Checked local subplan " + entry.string()}}}});
      parent.engine.includeStatistics(checked.engine);
      if (!proposal.at("accepted").boolean())
        return blocked("subgoal_policy",
                       Object{{"goal", name}, {"obligations", proposal.at("obligations")}});
      stage(proposal.at("changes"));
      solutions[name] = Object{{"entry", entry},
                               {"implementation", proposal.at("implementation").at("id")},
                               {"resolution", Object{{"id", manifest.at("id")},
                                                     {"revision", manifest.at("revision")}}},
                               {"proof", evidence.front().at("key")},
                               {"test", test},
                               {"steps", result.at("steps").array().size()},
                               {"plan_stats", result.at("plan_stats")}};
    }
    auto answer = solve(connect(root, root, false));
    if (answer.at("status") != "compatible" || !answer.at("obligations").array().empty())
      return blocked("unresolved_root", answer.at("obligations"),
                     answer.at("status") == "incompatible" ? "incompatible" : "unknown");
    Engine verification(parent.store, scratch.preview(), parent.options.cache);
    registerVerification(verification, parent.options.target, parent.options.runner,
                         parent.options.solver);
    auto report = verify(verification, parent.options.policy, parent.options.jobs);
    parent.engine.includeStatistics(verification);
    if (!report.ok())
      return blocked("publication_policy", report.value(verification));
    answer["strategy"] = "hierarchy";
    answer["authority"] = "specification";
    answer["authorized"] = parent.options.access == Access::Specification;
    answer["subplans"] = std::move(solutions);
    answer["scheduled_calls"] = calls;
    answer["changes"] = std::move(changes);
    return answer;
  }
};
} // namespace

Value hierarchy(Catalog &catalog, const Value &request) {
  if (!catalog.draft)
    throw Error("view", "a candidate transaction requires a branch or draft");
  if (encode(request).size() > 256 * 1024)
    throw Error("limit", "hierarchy request exceeds 256 KiB");
  try {
    if (request.find("partition")) {
      auto plan = partition(request);
      if (plan.at("goals").object().empty()) {
        auto simple = plan.object();
        simple.erase("goals");
        return catalog.specialize("compose", Object{}, normalize(simple, "compose"));
      }
      return Hierarchy(catalog).run(plan);
    }
    return Hierarchy(catalog).run(request);
  } catch (const Error &error) {
    if (error.code == "cache_miss")
      throw;
    return blocked("invalid_hierarchy", diagnostic(error));
  }
}
} // namespace graphc::api::stdlib
