#include "../Verification/Differentiation.h"
#include "Library.h"

namespace graphc::api {
namespace {
bool refreshable(const Snapshot &snapshot, const Node &entry, const Node &manifest) {
  auto *current = snapshot.find(entry.id);
  auto *previous = snapshot.find(manifest.id);
  if (!current && !previous)
    return false;
  if (!current || !previous || current->kind != NodeKind::Function ||
      !library::is(*previous, library::Derivative) ||
      previous->payload.at("source") != manifest.payload.at("source") ||
      previous->payload.at("entry") != manifest.payload.at("entry") ||
      previous->payload.at("request") != manifest.payload.at("request"))
    throw Error("conflict", "stable derivative identity is already in use", entry.id.str());
  if (readSignature(snapshot, entry.id) != Signature::fromPayload(entry.payload))
    throw Error("conflict", "refresh would change the derivative interface", entry.id.str());
  return true;
}
} // namespace

Value differentiation(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                      const Value &args) {
  (void)packages::installed(snapshot);
  Engine source(store, snapshot, options.cache);
  registerVerification(source, options.target, options.runner, options.solver);
  auto subject = id(args);
  (void)library::checkResolutions(source, options.policy, subject);
  auto request = detail::differentiationRequest(args.find("request") ? args.at("request")
                                                                     : Value(Object{}));
  auto derivation = source.run(detail::differentiationQuery(request), subject,
                               detail::derivationParameters(request));
  auto nodes = detail::derivatives(subject, request, derivation.bytes);
  const auto &entry = nodes[nodes.size() - 2];
  const auto &manifest = nodes.back();
  bool refresh = request.find("stable") && refreshable(snapshot, entry, manifest);
  auto staging = store.scratch(snapshot);
  Array changes;
  for (auto &node : nodes) {
    if (auto *existing = staging.find(node.id)) {
      if (existing->revision == node.revision)
        continue;
      if (!refresh || (node.id != entry.id && node.id != manifest.id))
        throw Error("conflict", "derivative identity is already in use", node.id.str());
      changes.emplace_back(
          Object{{"op", "graph.mutate"},
                 {"args", Object{{"id", node.id.str()},
                                 {"payload", node.payload},
                                 {"if_revision", existing->revision.hex()}}}});
    } else {
      changes.emplace_back(stdlib::creation(node));
    }
    staging.putExact(node);
  }
  Engine checked(store, staging.preview(), options.cache);
  registerVerification(checked, options.target, options.runner, options.solver);
  (void)library::checkResolutions(checked, options.policy, entry.id);
  bool verbose = flag(args, "verbose");
  auto plan = decode(derivation.bytes);
  auto sources = plan.at("sources").object();
  if (request.at("mode") == "jvp") {
    auto &sourceInfo = std::get<Object>(sources.at(subject.str()).data);
    sourceInfo["dual"] = entry.id.str();
  }
  Object answer{{"entry", entry.id.str()},
                {"manifest", manifest.id.str()},
                {"interface", entry.payload.at("interface")},
                {"sources", std::move(sources)},
                {"snapshot", snapshot.digest().hex()},
                {"request", request},
                {"artifact", derivation.output.hex()},
                {"changes", std::move(changes)},
                {"stats", statistics(source, verbose)},
                {"validation_stats", statistics(checked, verbose)}};
  if (auto *tape = plan.find("tape"))
    answer["tape"] = *tape;
  return answer;
}
} // namespace graphc::api
