#include "Optimization.h"
#include "graphc/Semantics/Function.h"

namespace graphc::detail::pgo {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("profile", std::move(message));
}
NodeID ref(const Value &data, std::string_view key) {
  return NodeID::parse(data.at(key).string());
}
} // namespace

NodeID tunedEntry(NodeID source) { return NodeID::named("pgo/tuned/1/" + source.str()); }
NodeID tuningManifest(NodeID source) { return NodeID::named("pgo/tuning/1/" + source.str()); }

// Frequency and raw timing vary per observation. Consensus is on the
// actual specialization or alternative body, with its source bindings.
std::optional<Value> consensus(const Array &profiles, const Value &policy) {
  require(profiles.size() >= 2 && profiles.size() <= 4,
          "expected two to four observation windows");
  std::optional<Value> choice;
  bool split = false;
  for (auto &profile : profiles) {
    auto &winner = select(profile, policy);
    auto hot = winner.at("hot");
    if (!hot.isNull())
      std::get<Object>(hot.data).erase("count");
    Value item =
        Object{{"source", profile.at("subject")},
               {"chosen", winner.at("source")},
               {"hot", hot},
               {"environment", profile.at("environment")},
               {"source_binding", profile.at("measurements").array().front().at("binding")},
               {"chosen_binding", winner.at("source_binding")}};
    if (choice) {
      for (auto field : {"source", "source_binding", "environment"})
        require(choice->at(field) == item.at(field), "inconsistent observation windows");
      split |= item != *choice;
    } else
      choice = std::move(item);
  }
  return split ? std::nullopt : choice;
}

void checkDecision(const Value &data) {
  auto source = ref(data, "source"), chosen = ref(data, "chosen"), entry = ref(data, "entry");
  require(entry == tunedEntry(source) && entry != chosen && entry != source,
          "invalid tuned entry");
  for (auto key : {"binding", "source_binding", "chosen_binding", "proof"})
    Digest::parse(data.at(key).string());
  auto epoch = data.at("epoch").integer();
  require(epoch >= 1 && (epoch == 1) == data.at("previous").isNull(), "invalid tuning epoch");
  if (epoch > 1)
    Digest::parse(data.at("previous").string());
  auto &profiles = data.at("profiles").array();
  auto &policy = data.at("policy");
  if (profiles.empty()) {
    require(epoch > 1 && policy.isNull() && source == chosen &&
                data.at("source_binding") == data.at("chosen_binding"),
            "invalid baseline rollback");
    return;
  }
  auto agreed = consensus(profiles, policy);
  require(agreed.has_value(), "windows do not agree");
  for (auto key : {"source", "chosen", "source_binding", "chosen_binding", "environment"})
    require(data.at(key) == agreed->at(key), "inconsistent tuning decision");
}

Node tunedFunction(const Value &data, const Value &chosen, const Signature &sig) {
  auto source = ref(data, "source");
  auto entry = tunedEntry(source);
  auto &profiles = data.at("profiles").array();
  if (profiles.empty())
    return functionNode(entry, chosen);
  std::optional<Node> expected;
  for (auto &profile : profiles) {
    auto &row = select(profile, data.at("policy"));
    auto derive = [&]() {
      if (row.at("id") == source.str())
        return functionNode(entry, chosen);
      auto method = candidate(source, profile, row, chosen, sig);
      require(method.id == ref(row, "id"), "incorrect window candidate identity");
      return functionNode(entry, method.payload);
    };
    auto next = derive();
    require(!expected || expected->revision == next.revision, "winning derivations disagree");
    expected.emplace(std::move(next));
  }
  return std::move(*expected);
}

std::string validateTuning(Context &ctx, NodeID id, const SemanticRead &manifest,
                           const Value &env) {
  auto &data = manifest.payload;
  auto canonical = library::record(id, data);
  require(manifest.kind == NodeKind::Environment && canonical.revision == manifest.revision,
          "invalid tuning manifest");
  require(data.at("environment") == env, "target or worker differs from the tuning decision");
  auto source = ref(data, "source"), entry = ref(data, "entry"), chosen = ref(data, "chosen");
  auto check = [&](NodeID subject, std::string_view key) {
    if (hash("blob", ctx.query("profile_binding", subject)).hex() != data.at(key))
      throw Error("stale_profile", "graph or compiled objects changed", subject.str());
  };
  check(source, "source_binding");
  check(chosen, "chosen_binding");
  check(entry, "binding");
  auto original = ctx.read(chosen);
  auto expected = tunedFunction(data, original.payload, readSignature(ctx, chosen, true));
  require(expected.revision == ctx.read(entry).revision,
          "tuned body differs from its derivation");
  auto proof = ctx.query("profile_equivalence", source, entry.str());
  require(decode(proof).at("status") == "proven" &&
              data.at("proof") == hash("blob", proof).hex(),
          "unestablished equivalence for tuned entry");
  return encode(Object{{"entry", entry.str()},
                       {"source", source.str()},
                       {"chosen", chosen.str()},
                       {"equivalence", data.at("proof")},
                       {"epoch", data.at("epoch")},
                       {"observations", data.at("profiles").array().size()},
                       {"status", "proven"}});
}
} // namespace graphc::detail::pgo
