#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Capabilities.h"
#include "graphc/Verification/Verification.h"
#include <set>

namespace graphc::packages {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("adapter_policy", std::move(message));
}

// Bind a sample to the actual adapter object, selection, ABI, runtime
// contract and target. Other operations in a service need not be granted
// to the standalone command used for the sample.
Digest providerPin(const std::string &symbol, const Value &binding, const Value &target) {
  auto fields = binding.object();
  fields.erase("grants");
  return hash("adapter-provider/1",
              encode(Array{GRAPHC_ADAPTER_PROBE_VERSION, target, symbol, std::move(fields)}));
}

void describeProvider(Object &providers, Object &identities, const Value &target,
                      std::string id, const Value &binding, bool transport) {
  auto &contract = binding.at("contract");
  auto pin = providerPin(id, binding, target).hex();
  Object row{{"provider", pin},
             {"kind", transport ? "transport" : "command"},
             {"abi", contract.at("abi")},
             {"library", contract.at("library")},
             {"version", contract.at("version")},
             {"object", binding.at("sha256")},
             {"assumptions", contract.at("assumptions")}};
  if (auto *package = binding.find("package")) {
    row["package"] = *package;
    row["release"] = binding.at("digest");
  }
  if (transport) {
    row["capability"] = contract.at("capability");
    if (auto *wrappers = contract.find("wrappers"))
      row["wrappers"] = *wrappers;
  } else {
    Array names;
    Object wrappers;
    for (auto &[name, limit] : binding.at("grants").object()) {
      names.emplace_back(name);
      identities[name] = pin;
      if (auto *w = contract.at("operations").at(name).find("wrapper"))
        wrappers[name] = *w;
    }
    row["operations"] = std::move(names);
    if (!wrappers.empty())
      row["wrappers"] = std::move(wrappers);
  }
  providers.emplace(std::move(id), std::move(row));
}
} // namespace

Object adapterPlan(Engine &engine, NodeID id) {
  auto &test = engine.view().at(id);
  auto &payload = test.payload;
  if (test.kind != NodeKind::Test || !payload.find("args") || !payload.find("expected") ||
      !payload.find("replay"))
    throw Error("adapter_probe", "expected a single replay unit or integration test",
                id.str());
  auto entry = NodeID::parse(payload.at("subject").string());
  auto sig = readSignature(engine.view(), entry);
  if (sig.effects.output || sig.capabilities.empty())
    throw Error("adapter_probe",
                "expected a native command with a typed result and no stdout effect",
                entry.str());
  auto replay = engine.run("run_test", id);
  auto report = decode(replay.bytes);
  if (report.at("status") != "passed" || !replay.reusable)
    throw Error("adapter_probe", "replay evidence did not pass", id.str());
  auto &calls = payload.at("replay").at("calls").array();
  if (calls.empty())
    throw Error("adapter_probe", "a native sample must exercise at least one operation",
                id.str());
  std::map<std::string, size_t> counts;
  for (auto &call : calls)
    ++counts[call.at("name").string()];
  Object observed;
  for (auto &[op, n] : counts)
    observed[op] = n;
  Array grants;
  for (auto &[name, op] : sig.capabilities)
    grants.emplace_back(name);
  auto evidenceKey = hash("verification", replay.identity.hex() + replay.inputs.hex()).hex();
  Object pin{{"id", id.str()},
             {"revision", test.revision.hex()},
             {"key", evidenceKey},
             {"evidence", replay.output.hex()}};
  return {{"format", "graphc.adapter-plan/1"},
          {"entry", entry.str()},
          {"test", std::move(pin)},
          {"grants", std::move(grants)},
          {"calls", std::move(observed)},
          {"basis", "replay"},
          {"live_executions", 0}};
}

Object adapterTrust(Engine &engine, const Value &resolution, const Value &policy) {
  auto &target = resolution.at("target");
  Object providers, identities;
  for (auto &[id, binding] : resolution.at("bindings").object())
    describeProvider(providers, identities, target, id, binding, false);
  if (auto *transport = resolution.find("transport"); transport && !transport->isNull())
    describeProvider(providers, identities, target, "$transport", *transport, true);
  Object observed;
  Array samples, missing;
  if (!policy.isNull()) {
    require(policy.object().size() == 4 && policy.at("format") == "graphc.adapter-policy/1",
            "expected graphc.adapter-policy/1, environment, require and observations");
    auto &environment = policy.at("environment").string();
    auto &reports = policy.at("observations").array();
    auto &required = policy.at("require").array();
    require(Type::validLabel(environment) && !reports.empty() && reports.size() <= 32 &&
                !required.empty() && required.size() <= MaxCapabilities,
            "expected a named environment, 1..32 reports and 1..32 operations");
    std::set<std::string> seen;
    size_t count = 0;
    for (auto &report : reports) {
      auto body = report.object();
      auto digest = report.at("digest").string();
      body.erase("digest");
      require(hash("adapter-observation/1", encode(body)).hex() == digest &&
                  seen.insert(digest).second,
              "observation digest mismatch or duplicate");
      require(report.at("format") == "graphc.adapter-observation/1" &&
                  report.at("status") == "passed" &&
                  report.at("environment") == environment && report.at("target") == target,
              "wrong observation status, environment or target");
      auto &tests = report.at("tests").array();
      require(!tests.empty() && tests.size() <= 32 && (count += tests.size()) <= 128 &&
                  tests.size() == report.at("live_executions").unsignedInteger(),
              "invalid probe test count");
      for (auto &test : tests) {
        auto pin = adapterPlan(engine, NodeID::parse(test.at("id").string()));
        require(pin.at("test") == test && pin.at("entry") == report.at("entry"),
                "stale adapter test or replay evidence");
        // Recover coverage from the current reviewed test. Do not trust a
        // reported count or a policy-supplied list of observed operations.
        for (auto &[op, times] : pin.at("calls").object()) {
          auto it = identities.find(op);
          require(it != identities.end() && report.at("providers").at(op) == it->second,
                  "adapter identity or grant changed for " + op);
          auto current = observed.contains(op) ? observed.at(op).unsignedInteger() : 0;
          observed[op] = current + times.unsignedInteger();
        }
      }
      samples.emplace_back(digest);
    }
    std::set<std::string> checked;
    for (auto &op : required) {
      auto &name = op.string();
      require(checked.insert(name).second && observed.contains(name),
              "missing or repeated operation coverage: " + name);
    }
  }
  for (auto &[name, pin] : identities)
    if (!observed.contains(name))
      missing.emplace_back(name);
  Object report{{"format", "graphc.adapter-trust/1"},
                {"resolution", resolution.at("digest")},
                {"providers", std::move(providers)},
                {"identities", std::move(identities)},
                {"checked", Array{"interface", "grants", "target", "object_identity"}},
                {"unobserved", std::move(missing)},
                {"observed_calls", std::move(observed)},
                {"observations", std::move(samples)},
                {"live_executions", 0},
                {"basis", policy.isNull() ? "declarations" : "operator_supplied_samples"},
                {"assumptions_discharged", false}};
  if (resolution.find("protocols"))
    report["lifetime_check"] = "graph";
  if (!policy.isNull()) {
    report["policy"] = hash("adapter-policy/1", encode(policy)).hex();
    report["environment"] = policy.at("environment");
  }
  report["digest"] = hash("adapter-trust/1", encode(report)).hex();
  return report;
}
} // namespace graphc::packages
