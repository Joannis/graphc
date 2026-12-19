#include "WorkspaceGraph.h"
#include "../Library/Bindings.h"
#include "Internal.h"
#include "graphc/Packages/Native.h"
#include <algorithm>
#include <llvm/ADT/StringExtras.h>
#include <set>

namespace graphc::api::workspace_graph {
namespace {
using namespace packages;

Value create(NodeID id, std::string_view kind, std::string_view name, Value payload) {
  return Object{{"op", "graph.create"},
                {"args", Object{{"id", id.str()},
                                {"kind", kind},
                                {"name", name},
                                {"payload", std::move(payload)}}}};
}

Value changes(Value op) { return Object{{"changes", Array{std::move(op)}}}; }

// Keep protocol transcripts readable in source. The reserved key cannot
// collide with a typed record label. The graph and replay engine see only
// ordinary canonical hex values. Never rewrite a function or its metadata.
void expandBytes(Value &value) {
  if (auto *list = std::get_if<Array>(&value.data)) {
    for (auto &item : *list)
      expandBytes(item);
    return;
  }
  auto *fields = std::get_if<Object>(&value.data);
  if (!fields)
    return;
  auto key = fields->find(PackageWorkspace::BytesFormat);
  if (key == fields->end()) {
    for (auto &[_, field] : *fields)
      expandBytes(field);
    return;
  }
  if (fields->size() != 1 || !std::holds_alternative<Array>(key->second.data))
    throw Error("bytes_fixture", "expected a graphc.bytes/1 array");
  std::string bytes;
  for (const auto &part : key->second.array()) {
    if (auto *text = std::get_if<std::string>(&part.data))
      bytes += *text;
    else if (auto *byte = std::get_if<int64_t>(&part.data);
             byte && *byte >= 0 && *byte <= 255)
      bytes.push_back(static_cast<char>(*byte));
    else
      throw Error("bytes_fixture", "expected UTF-8 fragments or octets in 0..255");
  }
  value = Object{{"hex", llvm::toHex(bytes, true)}};
}

void append(Array &items, Object &refs, const Value &doc, NodeID module, bool tests,
            bool segmented) {
  if (doc.object().size() != 1 + size_t(doc.find("refs") != nullptr))
    throw Error("workspace", "expected changes and optional refs in a package source file");
  if (auto *aliases = doc.find("refs")) {
    for (const auto &[name, id] : aliases->object())
      if (!refs.emplace(name, id).second && refs.at(name) != id)
        throw Error("reference", "inconsistent package alias " + name);
  }
  size_t index = 0;
  for (const auto &op : doc.at("changes").array()) {
    if (items.size() >= 4096)
      throw Error("limit", "at most 4096 changes per workspace member");
    auto fields = op.object();
    const auto &action = op.at("op").string();
    auto args = op.at("args").object();
    if (action == "graph.add_test")
      for (auto name : {"args", "expected", "replay", "input", "expected_output"})
        if (auto field = args.find(name); field != args.end())
          expandBytes(field->second);
    if (tests && action == "graph.add_test" && !args.contains("id")) {
      auto suffix = std::to_string(index);
      args["id"] = segmented ? module.str().substr(0, 24) + "1" +
                                   std::string(11 - suffix.size(), '0') + suffix
                             : NodeID::named(module.str() + "/test/" + suffix).str();
    }
    if (auto it = args.find("id"); it != args.end() && it->second.string().starts_with('$')) {
      auto alias = it->second.string().substr(1);
      refs.try_emplace(alias, NodeID::named(module.str() + "/alias/" + alias).str());
    }
    fields["args"] = std::move(args);
    items.emplace_back(std::move(fields));
    ++index;
  }
}

library::BindingIDs segments(NodeID module, NodeID subject, bool external) {
  auto assign = [](NodeID id, std::string_view tag) {
    auto text = id.str();
    text.replace(9, 4, tag);
    return NodeID::parse(text);
  };
  return {assign(subject, "e002"), assign(subject, "e003"),
          assign(module, external ? "e006" : "e005"), assign(subject, "e004"),
          assign(subject, "e001")};
}

Array terms(std::string_view key) {
  std::set<std::string> tokens;
  while (!key.empty()) {
    auto at = key.find_first_of("._");
    if (at)
      tokens.emplace(key.substr(0, at));
    if (at == key.npos)
      break;
    key.remove_prefix(at + 1);
  }
  return Array(tokens.begin(), tokens.end());
}

Object descriptor(const Manifest &manifest, const Value &boundary, std::string label,
                  const Node &fn, const Signature &signature, const Value &entry) {
  Object data;
  if (std::holds_alternative<Object>(entry.data))
    if (auto *semantic = entry.find("semantic"))
      data = semantic->object();
  auto key = manifest.name + "." + label;
  std::replace(key.begin(), key.end(), '-', '_');
  std::replace(label.begin(), label.end(), '_', ' ');
  data.try_emplace("key", key);
  data.try_emplace("description",
                   text(fn.metadata, "description", manifest.name + " " + label));
  data.try_emplace("terms", terms(data.at("key").string()));
  if (!signature.capabilities.empty()) {
    if (boundary.isNull())
      throw Error("native_contract",
                  "a buffered or native export needs a matching package contract",
                  fn.id.str());
    data.try_emplace("strategy", "linked");
    data.try_emplace("targets", boundary.at("targets"));
    data.try_emplace("limitations",
                     Array{"Handles expire at the end of one command or service step."});
    if (data.contains("external") && data.at("external") != boundary)
      throw Error("native_contract", "conflicting external contracts", fn.id.str());
    data["external"] = boundary;
  }
  return data;
}

NodeID target(const Value &entry, const Object &refs) {
  if (std::holds_alternative<Object>(entry.data) &&
      entry.object().size() != 1 + size_t(entry.find("semantic") != nullptr) +
                                   size_t(entry.find("classification") != nullptr))
    throw Error("workspace",
                "expected target and optional semantic and classification in an export");
  const auto &value = std::holds_alternative<Object>(entry.data) ? entry.at("target") : entry;
  auto &name = value.string();
  if (!name.starts_with('$'))
    return NodeID::parse(name);
  if (auto it = refs.find(name.substr(1)); it != refs.end())
    return NodeID::parse(it->second.string());
  throw Error("reference", "unknown exported alias " + name);
}
} // namespace

Documents scaffold(const Manifest &m) {
  const auto stem = m.module->str();
  auto fn = NodeID::named(stem + "/identity"), law = NodeID::named(stem + "/identity/law");
  auto test = NodeID::named(stem + "/identity/example");
  auto body = Array{"block", Array{"return", Array{"arg", 0}}};
  Value identity = Object{{"interface", Signature{{Type::I64}, Type::I64}.value()},
                          {"effects", "infer"},
                          {"body", std::move(body)}};
  Value claim =
      Object{{"subject", fn.str()},
             {"contract", Object{{"requires", true},
                                 {"ensures", Array{"eq", Array{"result"}, Array{"arg", 0}}},
                                 {"assumptions", Array{}}}}};
  Value example = Object{{"op", "graph.add_test"},
                         {"args", Object{{"id", test.str()},
                                         {"subject", fn.str()},
                                         {"args", Array{42}},
                                         {"expected", 42}}}};
  return {{"package.json", m.value()},
          {"graph.json",
           changes(create(fn, "function", m.name + ".identity", std::move(identity)))},
          {"contracts.json",
           changes(create(law, "contract", m.name + ".identity.law", std::move(claim)))},
          {"tests.json", changes(std::move(example))},
          {"exports.json", Object{{"exports", Object{{"identity", fn.str()}}}}}};
}

Value sourceBatch(NodeID module, const Documents &files, bool segmented, Object aliases) {
  Array items;
  for (auto file : {"graph.json", "contracts.json", "tests.json"})
    if (auto it = files.find(file); it != files.end())
      append(items, aliases, it->second, module, std::string_view(file) == "tests.json",
             segmented);
  return Object{{"changes", std::move(items)}, {"refs", std::move(aliases)}};
}

Member prepare(const Manifest &m, const Documents &files) {
  if (!m.module)
    throw Error("manifest", "a workspace member must declare its module");
  auto &declarations = files.at("exports.json");
  auto segmented = declarations.find("identity") != nullptr;
  if ((segmented && declarations.at("identity") != "segments/1") ||
      declarations.object().size() !=
          1 + size_t(segmented) + size_t(declarations.find("entry") != nullptr))
    throw Error("workspace", "expected exports with optional entry and identity");
  auto &exports = declarations.at("exports").object();
  if (exports.empty() || exports.size() > 256)
    throw Error("workspace", "expected 1..256 public exports");
  return {m, declarations, sourceBatch(*m.module, files, segmented), {}};
}

Module assemble(Transaction &tx, const Member &member) {
  auto locals = stageSources(tx, member.batch);
  auto graph = tx.preview();
  std::map<NodeID, std::vector<NodeID>> tests, laws;
  std::set<NodeID> functions;
  for (auto uuid : locals) {
    const auto &node = graph.at(uuid);
    if (node.kind == NodeKind::Function)
      functions.insert(uuid);
    if (node.kind == NodeKind::Test || node.kind == NodeKind::Contract)
      (node.kind == NodeKind::Test ? tests : laws)[id(node.payload, "subject")].push_back(
          uuid);
  }
  const auto &m = member.manifest;
  auto boundary = m.native;
  if (!m.nativeDependency.empty()) {
    auto deps = packages::installed(graph);
    if (!deps || !deps->lock.packages.contains(m.nativeDependency))
      throw Error("native_contract", "missing native dependency " + m.nativeDependency);
    boundary = deps->lock.packages.at(m.nativeDependency).manifest.native;
    if (boundary.isNull())
      throw Error("native_contract",
                  "expected a direct native provider " + m.nativeDependency);
  }
  Module api;
  if (auto *entry = member.exports.find("entry"))
    api.entry = entry->string();
  std::map<NodeID, Digest> generated;
  for (const auto &[label, entry] : member.exports.at("exports").object()) {
    auto subject = target(entry, member.batch.at("refs").object());
    if (!functions.contains(subject))
      throw Error("workspace", "unknown local function for export " + label, subject.str());
    auto examples = tests[subject];
    if (examples.empty())
      throw Error("workspace", "missing test for export " + label, subject.str());
    Export item{subject, readSignature(graph, subject)};
    if (std::holds_alternative<Object>(entry.data))
      if (auto *policy = entry.find("classification")) {
        if (policy->isNull())
          throw Error("module", "null classification");
        item.classification = *policy;
      }
    const Node *contract = nullptr;
    for (auto law : laws[subject]) {
      const auto &claim = graph.at(law);
      item.contracts.emplace(law, claim.revision);
      if (!contract)
        contract = &claim;
      else
        examples.push_back(law);
    }
    auto data = descriptor(m, boundary, label, graph.at(subject), item.signature, entry);
    std::optional<library::BindingIDs> ids;
    if (member.exports.find("identity"))
      ids = segments(*m.module, subject, !item.signature.capabilities.empty());
    auto nodes = library::makeBindings(subject, item.signature, data, examples, contract,
                                       ids ? &*ids : nullptr);
    for (auto &node : nodes) {
      auto [it, added] = generated.emplace(node.id, node.revision);
      if ((added && tx.find(node.id)) || (!added && it->second != node.revision))
        throw Error("package_collision", "conflicting semantic identity", node.id.str());
      if (added)
        tx.putExact(node);
    }
    api.exports.emplace(label, std::move(item));
  }
  if (tx.find(*m.module))
    throw Error("package_collision", "public module UUID already in use", m.module->str());
  tx.putExact(api.node(*m.module, Object{{"name", m.name}}));
  return api;
}
} // namespace graphc::api::workspace_graph
