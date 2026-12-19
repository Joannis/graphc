#include "graphc/Semantics/Module.h"
#include <set>

namespace graphc {
namespace {
void require(bool valid, const char *reason) {
  if (!valid)
    throw Error("module", reason);
}

void checkClassification(const Value &rule, const Signature &sig) {
  require(rule.at("format") == Module::Classification &&
              rule.object().size() == 3 + size_t(rule.find("input_labels") != nullptr),
          "expected graphc.classification/1 with params, result and optional input_labels");
  auto labels = [](const Value &list) {
    std::string last;
    require(list.array().size() <= 16, "at most 16 classification labels");
    for (auto &tag : list.array()) {
      require(Type::validLabel(tag.string()) && tag.string() > last,
              "classification labels must be sorted, unique identifiers");
      last = tag.string();
    }
  };
  auto mark = [&](const Value &item) {
    if (item.object().empty())
      return;
    require(item.object().size() == 1 && !item.at("labels").array().empty(),
            "expected an empty mark or a nonempty labels array");
    labels(item.at("labels"));
  };
  auto &params = rule.at("params").array();
  require(params.size() == sig.parameters.size(), "classification arity mismatch");
  for (auto &param : params)
    mark(param);
  mark(rule.at("result"));
  if (auto *input = rule.find("input_labels")) {
    require(sig.effects.input && !input->array().empty(), "unexpected input classification");
    labels(*input);
  }
}

template <typename ReadSignature, typename ReadClaim>
void check(NodeID id, SemanticRead node, ReadSignature signature, ReadClaim claim) try {
  require(node.kind == NodeKind::Module, "expected a module");
  auto module = Module::parse(node.payload);
  require(node.dependencies == module.dependencies(), "module edges do not match exports");
  for (const auto &[label, descriptor] : module.exports) {
    auto subject = descriptor.target;
    if (signature(subject) != descriptor.signature)
      throw Error("export_abi", "signature or effects changed for " + label, subject.str());
    for (const auto &[contract, revision] : descriptor.contracts) {
      auto statement = claim(contract);
      if (statement.kind != NodeKind::Contract || statement.revision != revision ||
          statement.payload.at("subject").string() != subject.str())
        throw Error("export_contract", "invalid subject or revision for " + label,
                    contract.str());
    }
  }
} catch (const Error &e) {
  throw e.atNode(id.str());
}

template <typename Validate>
ExportTable collect(const Snapshot &snapshot, Validate validate) {
  ExportTable table{};
  Array identity{1};
  for (auto id : snapshot.select({NodeKind::Module})) {
    const auto &node = snapshot.at(id);
    if (!Module::accepts(node))
      continue;
    validate(node);
    identity.emplace_back(Array{id.str(), node.revision.hex()});
    const auto &api = node.payload.at("interface");
    if (auto *entry = api.find("entry")) {
      if (table.entry)
        throw Error("ambiguous_entry", "multiple modules set a default entry", id.str());
      table.entry = entry->string();
    }
    for (const auto &[label, item] : api.at("exports").object()) {
      if (table.names.size() >= 65536)
        throw Error("limit", "at most 65536 public names per snapshot", id.str());
      auto target = NodeID::parse(item.at("target").string());
      if (!table.names.try_emplace(label, ExportTable::Binding{id, target}).second)
        throw Error("ambiguous_entry", "duplicate export " + label, id.str());
    }
  }
  table.digest = hash("public-interface", encode(identity));
  return table;
}
} // namespace

Object Export::description() const {
  auto descriptor = signature.description();
  descriptor["target"] = target.str();
  if (!classification.isNull())
    descriptor["classification"] = classification;
  if (!contracts.empty()) {
    Object pins;
    for (auto &[id, digest] : contracts)
      pins.emplace(id.str(), digest.hex());
    descriptor["contracts"] = std::move(pins);
  }
  return descriptor;
}

bool Module::validName(std::string_view label) {
  return Type::validLabel(label) && label.find("__") == std::string_view::npos;
}

bool Module::reserved(const Value &payload) {
  auto *format = payload.find("format");
  auto *s = format ? std::get_if<std::string>(&format->data) : nullptr;
  return s && s->starts_with("graphc.exports/");
}

bool Module::accepts(const Node &node) {
  return node.kind == NodeKind::Module && reserved(node.payload);
}

Module Module::parse(const Value &payload) {
  require(payload.at("format") == Format || payload.at("format") == ClassifiedFormat,
          "unsupported export format");
  std::map<NodeID, Value> classifications;
  const auto &api = payload.at("interface");
  const auto &names = api.at("exports").object();
  require(!names.empty() && names.size() <= 256, "expected 1..256 exports");
  Module module;
  for (const auto &[label, value] : names) {
    require(validName(label), "invalid public name");
    Export descriptor{NodeID::parse(value.at("target").string()),
                      Signature::fromPayload(value)};
    if (auto *contracts = value.find("contracts")) {
      require(contracts->object().size() <= 64, "at most 64 guarantees per export");
      for (const auto &[id, revision] : contracts->object())
        descriptor.contracts.emplace(NodeID::parse(id), Digest::parse(revision.string()));
    }
    if (auto *rule = value.find("classification")) {
      checkClassification(*rule, descriptor.signature);
      descriptor.classification = *rule;
    }
    auto [it, added] =
        classifications.try_emplace(descriptor.target, descriptor.classification);
    require(added || it->second == descriptor.classification,
            "conflicting classifications on export aliases");
    module.exports.emplace(label, std::move(descriptor));
  }
  if (auto *entry = api.find("entry")) {
    require(names.contains(entry->string()), "entry must name a local export");
    module.entry = entry->string();
  }
  // Reject extensions, noncanonical UUIDs and redundant empty pins.
  require(module.payload() == payload, "expected canonical export descriptors");
  return module;
}

Value Module::payload() const {
  Object names;
  for (const auto &[label, item] : exports)
    names.emplace(label, item.description());
  Object api{{"exports", std::move(names)}};
  if (entry)
    api["entry"] = *entry;
  bool classified = false;
  for (auto &[key, item] : exports)
    classified |= !item.classification.isNull();
  return Object{{"format", classified ? ClassifiedFormat : Format},
                {"interface", std::move(api)}};
}

std::vector<Dependency> Module::dependencies() const {
  std::set<Dependency> edges;
  for (const auto &[label, item] : exports) {
    edges.insert({item.target, DependencyKind::ABI});
    for (const auto &[id, revision] : item.contracts)
      edges.insert({id, DependencyKind::Contract});
  }
  return {edges.begin(), edges.end()};
}

Node Module::node(NodeID id, Value metadata) const try {
  auto data = payload();
  (void)parse(data);
  return Node(id, NodeKind::Module, std::move(data), dependencies(), std::move(metadata));
} catch (const Error &e) {
  throw e.atNode(id.str());
}

NodeID ExportTable::resolve(std::optional<std::string_view> requested) const {
  if (!requested && entry)
    requested = *entry;
  if (requested) {
    auto match = names.find(*requested);
    if (match != names.end())
      return match->second.target;
    throw Error("missing_entry", "no matching public export");
  }
  throw Error("missing_entry", "no default entry, choose an export");
}

void Module::registerCheck(Engine &engine) {
  engine.define("check_module", GRAPHC_MODULE_VERSION,
                Object{{"formats", Array{Module::Format, Module::ClassifiedFormat}}},
                [](Context &ctx, NodeID id, const Value &) {
                  auto node = ctx.read(id);
                  check(
                      id, node,
                      [&](NodeID target) { return readSignature(ctx, target, true); },
                      [&](NodeID target) { return ctx.read(target); });
                  return node.revision.hex();
                });
}

ExportTable publicExports(Engine &engine) {
  return collect(engine.view(),
                 [&](const Node &node) { engine.run("check_module", node.id); });
}

void validateModule(const Snapshot &snapshot, const Node &node) {
  auto read = [&](NodeID target) {
    const auto &n = snapshot.at(target);
    return SemanticRead{n.kind, n.payload, n.dependencies, n.revision};
  };
  check(
      node.id, {node.kind, node.payload, node.dependencies, node.revision},
      [&](NodeID target) { return readSignature(snapshot, target, true); }, read);
}

ExportTable publicExports(const Snapshot &snapshot) {
  return collect(snapshot, [&](const Node &node) { validateModule(snapshot, node); });
}
} // namespace graphc
