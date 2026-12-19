#include "graphc/Packages/Native.h"
#include "graphc/Packages/Package.h"
#include <algorithm>
#include <set>

namespace graphc::packages {
namespace {
// Export descriptors already participate in package interface hashes and
// upgrade checks. Project the declarations used by this entry only. Do not
// make a policy receipt depend on unrelated package revisions.
Object boundaries(const Snapshot &source, const Installation *installation, NodeID entry) {
  Object all;
  auto add = [&](const Module &module, std::string owner) {
    for (auto &[name, item] : module.exports) {
      if (item.classification.isNull())
        continue;
      auto [it, added] =
          all.try_emplace(item.target.str(), Object{{"source", owner + "." + name},
                                                    {"classification", item.classification}});
      if (!added && it->second.at("classification") != item.classification)
        throw Error("information_flow", "conflicting classifications on the same target",
                    item.target.str());
    }
  };
  if (installation)
    for (auto &[name, library] : installation->libraries)
      add(library.api, name);
  for (auto id : source.select({NodeKind::Module})) {
    auto &node = source.at(id);
    if (!Module::accepts(node) || node.payload.at("format") != Module::ClassifiedFormat)
      continue;
    validateModule(source, node);
    add(Module::parse(node.payload), id.str());
  }
  if (all.empty())
    return {};
  Object selected;
  std::vector<NodeID> work{entry};
  std::set<NodeID> seen;
  size_t bytes = 0;
  while (!work.empty()) {
    auto id = work.back();
    work.pop_back();
    if (!seen.insert(id).second)
      continue;
    if (auto it = all.find(id.str()); it != all.end()) {
      bytes += encode(it->second).size();
      if (bytes > 256 * 1024 || selected.size() >= 256)
        throw Error("obligation_width",
                    "more than 256 classified exports or 256 KiB of policies", entry.str());
      selected.emplace(*it);
    }
    for (auto edge : source.at(id).dependencies)
      if (edge.kind == DependencyKind::Implementation)
        work.push_back(edge.target);
  }
  return selected;
}
} // namespace

Value bindClassifications(const Snapshot &source, const Installation *installation,
                          NodeID entry, const Value &policy) {
  auto pins = boundaries(source, installation, entry);
  if (policy.isNull()) {
    if (!pins.empty())
      throw Error("obligation_policy",
                  "classified export requires a checked application: " +
                      pins.begin()->second.at("source").string(),
                  entry.str());
    return {};
  }
  auto &format = policy.at("format");
  if (format == ClassifiedObligations) {
    if (pins.empty() || !policy.find("classifications") ||
        policy.at("classifications") != pins)
      throw Error("obligation_policy",
                  "approved classifications differ from reachable exports", entry.str());
    return policy;
  }
  if (format != Obligations || policy.find("classifications"))
    throw Error("obligation_policy",
                "source classifications must come from the public interface");
  if (pins.empty())
    return policy;
  auto checked = policy.object();
  checked["format"] = ClassifiedObligations;
  checked["classifications"] = std::move(pins);
  return checked;
}

void checkStateClassification(const Value &policy) {
  // A service passes the returned state back to the same entry. Aggregate
  // labels conservatively cover both action and state.
  auto *result = policy.find("result");
  auto *labels = result ? result->find("labels") : nullptr;
  if (!labels || labels->array().empty())
    return;
  auto *params = policy.find("params");
  auto *input =
      params && params->array().size() == 2 ? params->array()[1].find("labels") : nullptr;
  for (auto &tag : labels->array())
    if (!input || std::ranges::find(input->array(), tag) == input->array().end())
      throw Error("information_flow", "service state drops classification " + tag.string());
}
} // namespace graphc::packages
