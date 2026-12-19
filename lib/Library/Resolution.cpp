#include "Plan.h"
#include "graphc/Lowering/Tensor.h"
#include <set>

namespace graphc::library {
namespace {
Value pass(const Type &source, const Type &parameter, Value value) {
  if (source == parameter) {
    if (source.owner())
      return Array{"move", std::move(value)};
    return value;
  }
  if (source.owner() && parameter == source.readType())
    return Array{"borrow", std::move(value)};
  throw Error("composition", "incompatible connection or ownership transfer");
}

NodeID ref(const Value &payload, std::string_view key) {
  return NodeID::parse(payload.at(key).string());
}

std::set<NodeID> closure(const Snapshot &snapshot, NodeID root,
                         const std::map<NodeID, std::vector<NodeID>> &origins) {
  std::set<NodeID> result;
  std::vector<NodeID> pending{root};
  while (!pending.empty()) {
    auto subject = pending.back();
    pending.pop_back();
    if (!result.insert(subject).second)
      continue;
    if (auto source = origins.find(subject); source != origins.end())
      pending.insert(pending.end(), source->second.begin(), source->second.end());
    const auto &node = snapshot.at(subject);
    for (auto edge : node.dependencies)
      if (edge.kind == DependencyKind::Implementation ||
          (edge.kind == DependencyKind::Interface && is(node, tensor::Format)))
        pending.push_back(edge.target);
  }
  return result;
}
} // namespace

Node pipeline(const Snapshot &snapshot, NodeID entry, std::span<const NodeID> subjects) {
  if (subjects.empty() || subjects.size() > 8)
    throw Error("composition", "expected one to eight selected functions");
  Signature sig = readSignature(snapshot, subjects.front());
  std::vector<Value> calls;
  for (size_t i = 0; i < subjects.size(); ++i) {
    auto callee = readSignature(snapshot, subjects[i]);
    if (entry == subjects[i])
      throw Error("composition", "recursive pipeline");
    Array call{"call", subjects[i].str()};
    if (i == 0) {
      for (size_t j = 0; j < sig.parameters.size(); ++j)
        call.emplace_back(pass(sig.parameters[j], callee.parameters[j], Array{"arg", j}));
    } else {
      if (callee.parameters.size() != 1)
        throw Error("composition", "expected a unary continuation");
      call.emplace_back(pass(sig.result, callee.parameters[0], Array{"local", 0}));
    }
    sig.result = callee.result;
    sig.failure = callee.failure;
    sig.effects.memory |= callee.effects.memory;
    sig.effects.input |= callee.effects.input;
    sig.effects.output |= callee.effects.output;
    for (const auto &[name, abi] : callee.capabilities) {
      auto [it, inserted] = sig.capabilities.emplace(name, abi);
      if (!inserted && it->second != abi)
        throw Error("composition", "incompatible provider interfaces for " + name);
    }
    calls.emplace_back(std::move(call));
  }
  auto body = std::move(calls.back());
  for (size_t i = calls.size() - 1; i > 0; --i)
    body = Array{"let", std::move(calls[i - 1]), std::move(body)};
  return makeFunction(entry, sig, std::move(body));
}

Digest policyKey(const EvidencePolicy &policy) {
  return hash("library/resolution-policy/1", encode(policy.value()));
}

Array targetObjects(Engine &engine, NodeID subject) {
  Array objects;
  for (auto &unit : compileUnits(engine, subject, 1, UnitOutput::DigestOnly))
    objects.emplace_back(Object{{"id", unit.id.str()}, {"digest", unit.digest.hex()}});
  return objects;
}

Array checkResolutions(Engine &engine, const EvidencePolicy &policy,
                       std::optional<NodeID> root, bool live,
                       std::optional<uint64_t> runtimeMemory,
                       std::optional<std::string_view> outputTarget) {
  const auto &snapshot = engine.view();
  std::vector<NodeID> manifests;
  for (auto id : snapshot.select({NodeKind::Environment}))
    if (isResolution(snapshot.at(id)) || is(snapshot.at(id), Specialization) ||
        is(snapshot.at(id), Derivative) || isOptimization(snapshot.at(id)))
      manifests.push_back(id);
  if (manifests.empty())
    return {};
  validate(snapshot);
  // A transformed program relies on the admissibility of its sources even
  // when specialization or differentiation removed the original call edges.
  std::map<NodeID, std::vector<NodeID>> origins;
  for (auto id : manifests) {
    auto &node = snapshot.at(id);
    if (!is(node, Derivative) && !isOptimization(node))
      continue;
    auto &sources = origins[ref(node.payload, "entry")];
    if (!sources.empty())
      throw Error(is(node, Derivative) ? "differentiation" : "profile",
                  "ambiguous transformation provenance", id.str());
    sources.push_back(ref(node.payload, "source"));
    if (isOptimization(node))
      sources.push_back(ref(node.payload, "chosen"));
  }
  auto reachable = root ? closure(snapshot, *root, origins) : std::set<NodeID>{};
  Array results;
  for (auto manifest : manifests) {
    const auto &node = snapshot.at(manifest);
    const auto &data = node.payload;
    auto entry = ref(data, "entry");
    if (root && !reachable.contains(entry) && *root != manifest)
      continue;
    if (isOptimization(node)) {
      if (outputTarget)
        throw Error("stale_profile", "CPU workload cannot authorize another backend",
                    manifest.str());
      auto checked = engine.run("check_optimization", manifest);
      results.emplace_back(Object{{"id", manifest.str()},
                                  {"revision", node.revision.hex()},
                                  {"entry", entry.str()},
                                  {"optimization", checked.output.hex()}});
      continue;
    }
    if (is(node, Derivative)) {
      auto checked = engine.run("check_derivative", manifest);
      results.emplace_back(Object{{"id", manifest.str()},
                                  {"revision", node.revision.hex()},
                                  {"entry", entry.str()},
                                  {"derivative", checked.output.hex()}});
      continue;
    }
    if (is(node, Specialization)) {
      auto checked = engine.run("specialization", manifest);
      auto evidence = decode(checked.bytes);
      if (evidence.at("status") != "checked")
        throw Error("generic", "required algebraic law is " + evidence.at("status").string(),
                    manifest.str());
      results.emplace_back(Object{{"id", manifest.str()},
                                  {"revision", node.revision.hex()},
                                  {"entry", entry.str()},
                                  {"specialization", checked.output.hex()}});
      continue;
    }
    if (outputTarget && data.at("target").at("triple").string() != *outputTarget)
      throw Error("stale_resolution",
                  "pinned target does not authorize " + std::string(*outputTarget),
                  manifest.str());
    if (live && !readSignature(snapshot, entry).capabilities.empty()) {
      auto *mode = data.at("request").find("external");
      if (!mode || *mode != "live")
        throw Error("capability_denied", "resolution does not admit a live process provider",
                    manifest.str());
    }
    auto require = [&](bool ok, std::string why) {
      if (!ok)
        throw Error("stale_resolution", std::move(why), manifest.str());
    };
    require(data.at("policy") == policyKey(policy).hex(),
            "launch policy differs from pinned selection");
    if (runtimeMemory && readSignature(snapshot, entry).effects.memory)
      if (auto *budget = data.at("request").find("memory_bytes"))
        require(*runtimeMemory >= budget->unsignedInteger(),
                "runtime memory is below the selection assumption");
    auto selected = decode(engine.run("library_resolution", manifest).bytes);
    auto recovery = validateSelection(engine, node);
    Object result{{"id", manifest.str()},
                  {"revision", node.revision.hex()},
                  {"entry", entry.str()},
                  {"steps", std::move(selected)}};
    if (!recovery.empty())
      result["semantic_obligations"] = std::move(recovery);
    if (auto *bounds = data.find("bounds"))
      result["bounds"] = *bounds;
    if (auto *step = data.at("request").find("result_step"))
      result["result_step"] = *step;
    results.emplace_back(std::move(result));
  }
  return results;
}
} // namespace graphc::library
