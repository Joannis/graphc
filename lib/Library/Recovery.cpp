#include "Dataflow.h"
#include "graphc/Packages/Native.h"
#include "graphc/Packages/Package.h"
#include <set>

namespace graphc::library {
namespace {
void require(bool ok, const std::string &message) {
  if (!ok)
    throw Error("composition", message);
}

struct Outcome {
  Value success;
  Value failure;
};

// A status convention is a caller requirement. In particular zero need
// not mean success for every operation returning an integer.
Outcome decision(const Value &step, const Type &type, const Type &output) {
  auto *expect = step.find("expect"), *error = step.find("error");
  auto failed = [&](Value code, const Type &source) {
    auto &target = output.part(1);
    if (error) {
      target.validate(*error);
      code = Array{"literal", target.value(), *error};
    } else
      require(source == target, "supply an error mapping for this outcome");
    return Array{"error", output.part(0).value(), std::move(code)};
  };
  Array local{"local", 0};
  if (expect) {
    require(type.kind() == Type::Kind::Integer, "expect requires an integer status");
    type.validate(*expect);
    return {Array{"eq", local, Array{"literal", type.value(), *expect}}, failed(local, type)};
  }
  if (type.kind() == Type::Kind::Result)
    return {Array{"is_ok", local}, failed(Array{"unwrap_error", local}, type.part(1))};
  if (error) {
    require(type == Type::Bool, "error requires a Boolean, Result or expected status");
    return {local, failed(local, type)};
  }
  return {};
}

// Each protected region returns a Result. Save that value, run the
// deferred call exactly once, then decide both results. A secondary
// failure cannot replace the original error or skip the outer cleanup.
Value protect(Value body, Value cleanup, Outcome outcome) {
  require(!outcome.success.isNull(), "specify a cleanup success test and error mapping");
  Array saved{"local", 1};
  Array combine{"if", Array{"is_ok", saved},
                Array{"if", outcome.success, saved, std::move(outcome.failure)},
                Array{"if", std::move(outcome.success), saved, saved}};
  return Array{"let", std::move(body), Array{"let", std::move(cleanup), std::move(combine)}};
}
} // namespace

// Expand the authoring form before matching. The canonical suffix is
// searched, priced and pinned like all other calls in a dataflow plan.
void expandRecovery(Object &request) {
  const auto &policy = request.at("recovery");
  require(policy.at("format") == packages::Obligations, "expected graphc.obligations/1");
  policy.at("operations").object();
  require(request.contains("steps"), "recovery requires a dataflow schedule");
  auto steps = request.at("steps").array();
  require(!steps.empty() && steps.size() <= 8, "expected one to eight calls");
  auto count = steps.size();
  for (size_t i = count; i > 0; --i) {
    auto step = steps[i - 1].object();
    auto deferred = step.extract("defer");
    if (deferred.empty())
      continue;
    auto cleanup = deferred.mapped().object();
    require(steps.size() < 8 && !step.contains("cleanup_for") && !step.contains("when") &&
                !cleanup.contains("cleanup_for") && !cleanup.contains("defer") &&
                !cleanup.contains("when"),
            "invalid deferred call or more than eight calls including cleanup");
    cleanup["cleanup_for"] = i - 1;
    cleanup.try_emplace("args", Array{Array{"step", i - 1}});
    steps[i - 1] = std::move(step);
    steps.emplace_back(std::move(cleanup));
  }
  for (size_t i = 0; i < steps.size(); ++i)
    if (steps[i].find("cleanup_for")) {
      require(i && (!request.contains("result_step") ||
                    request.at("result_step").unsignedInteger() == i - 1),
              "return the last ordinary call before cleanup");
      request["result_step"] = i - 1;
      break;
    }
  request["steps"] = std::move(steps);
}

std::set<size_t> consumedResults(const Value &request, size_t selected) {
  std::set<size_t> used{selected};
  auto visit = [&](const Value &ref) {
    auto *source = &ref;
    while (source->array().front() == "field")
      source = &source->array()[1];
    if (source->array().front() == "step")
      used.insert(source->array()[1].unsignedInteger());
  };
  for (const auto &step : request.at("steps").array()) {
    for (const auto &arg : step.at("args").array())
      visit(arg);
    if (auto *when = step.find("when")) {
      visit(*when);
      visit(step.at("otherwise"));
    }
  }
  return used;
}

Value recoveryBody(const Value &request, const Type &output, Array calls,
                   std::span<const Type> results, size_t selected) {
  const auto &steps = request.at("steps").array();
  auto used = consumedResults(request, selected);
  Value value = Array{"local", 0};
  if (results[selected].kind() == Type::Kind::Result)
    value = Array{"unwrap", std::move(value)};
  Value body = Array{"ok", output.part(1).value(), std::move(value)};
  size_t next = selected + 1;
  for (size_t n = selected + 1; n > 0; --n) {
    auto index = n - 1;
    auto decisionHere = decision(steps[index], results[index], output);
    bool result = results[index].kind() == Type::Kind::Result;
    require(!decisionHere.success.isNull() || used.contains(index),
            "unhandled result at step " + std::to_string(index) +
                ", declare expect or error");
    auto guard = [&]() {
      if (!decisionHere.success.isNull())
        body = Array{"if", std::move(decisionHere.success), std::move(body),
                     std::move(decisionHere.failure)};
    };
    // A Result exposes its success payload only inside the success arm.
    // Other calls install their cleanup after the attempt, even on a
    // failed status (for example a failed statement preparation).
    if (!result)
      guard();
    if (next < steps.size() && steps[next].at("cleanup_for") == index) {
      require(!steps[index].find("when"), "cannot defer from a conditional call");
      body = protect(std::move(body), std::move(calls[next]),
                     decision(steps[next], results[next], output));
      ++next;
    }
    if (result)
      guard();
    body = Array{"let", std::move(calls[index]), std::move(body)};
  }
  require(next == steps.size(), "unattached cleanup call");
  return body;
}

Value recoveryPolicy(std::span<const Match> calls, const Value &policy) {
  auto merged = policy.object();
  auto operations = policy.at("operations").object();
  for (const auto &match : calls) {
    const auto &entry = *match.entry;
    if (entry.sig.capabilities.empty())
      continue;
    const auto &external = entry.applicability->payload.at("external");
    require(packages::isNativeABI(external.at("abi")),
            "recovery requires installed native operation contracts");
    for (const auto &[name, _] : entry.sig.capabilities)
      if (auto *pin = external.at("operations").at(name).find("obligations"))
        if (!operations.emplace(name, *pin).second && operations.at(name) != *pin)
          throw Error("obligation_policy", "conflicting package rule for " + name);
  }
  merged["operations"] = std::move(operations);
  return merged;
}

Object checkRecovery(Engine &engine, NodeID entry, const Value &request, Array &outstanding) {
  const auto &policy = request.at("recovery");
  bool tracked = false;
  auto &view = engine.view();
  if (!readSignature(view, entry).capabilities.empty()) {
    auto installation = packages::installed(view);
    require(installation.has_value(), "recovery requires installed native sites");
    auto operations = policy.at("operations").object();
    tracked = packages::checkApplicationResources(view, *installation, entry, false,
                                                  &operations, true);
    require(policy.at("operations") == operations, "missing a pinned operation policy");
  }
  auto report = packages::checkObligations(engine, entry, policy, outstanding);
  report["package_resources_checked"] = tracked;
  return report;
}
} // namespace graphc::library
