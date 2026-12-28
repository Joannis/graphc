#include "../Graph/Operands.h"
#include "../Verification/Component.h"
#include "Internal.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Async.h"
#include "graphc/Verification/Library.h"
#include <algorithm>

namespace graphc::packages {
namespace {
using namespace internal;

// Retain the canonical bytes of bundles and receipts whose functions use
// an earlier language. Buffer bounds are part of the v16 call interface.
bool variantDescriptor(const Value &type) {
  if (auto *fields = std::get_if<Object>(&type.data)) {
    if (fields->contains("variant"))
      return true;
    if (auto *members = type.find("record"))
      fields = std::get_if<Object>(&members->data);
    if (fields)
      for (auto &[key, child] : *fields)
        if (variantDescriptor(child))
          return true;
  } else if (auto *items = std::get_if<Array>(&type.data))
    return std::ranges::any_of(*items, variantDescriptor);
  return false;
}

int requiredSemantics(const Node &node) {
  if (library::is(node, library::Tuning) || library::is(node, AsyncPlan::Format) ||
      library::is(node, tensor::Format))
    return 19;
  if (library::is(node, library::Template) || library::is(node, library::Specialization) ||
      library::is(node, library::Derivative) || library::is(node, library::Optimization))
    return 18;
  // Inspect declared types and operation positions only. A payload value,
  // record field or enum label named "variant" must not change an old pin.
  auto &payload = node.payload;
  if (TypeDefinition::accepts(node))
    return variantDescriptor(payload.at("layout")) ? 18 : BaseSemantics;
  if (Constant::accepts(node))
    return variantDescriptor(payload.at("resources").at("type")) ? 18 : BaseSemantics;
  int version = BaseSemantics;
  auto visit = [&](auto &self, const Value &expr) -> void {
    auto *args = std::get_if<Array>(&expr.data);
    if (version == 21 || !args || args->empty())
      return;
    auto &op = args->front();
    if (op == "base64_encode" || op == "base64_decode" || op == "base64_decode_into") {
      version = 21;
    }
    if (op == "node_count") {
      version = std::max(version, 19);
      return;
    }
    if (op == "variant" || op == "case_index" || op == "case_field" || op == "is_case" ||
        (args->size() >= 2 &&
         (op == "ok" || op == "error" || op == "literal" || op == "vector" ||
          op == "alloc") &&
         variantDescriptor((*args)[1]))) {
      version = std::max(version, 18);
    }
    if (op == "text_literal" || op == "bytes_literal")
      version = std::max(version, 16);
    if (op == "emit_text")
      version = std::max(version, 15);
    detail::eachOperand(
        expr, [&](const Value &child, size_t, std::string_view) { self(self, child); });
  };
  if (node.kind == NodeKind::Function) {
    if (payload.find("failure") || payload.find("inline"))
      version = 20;
    if (variantDescriptor(payload.at("interface")))
      version = std::max(version, 18);
    if (auto *caps = payload.find("capabilities"))
      for (const auto &[_, endpoint] : caps->object()) {
        if (variantDescriptor(endpoint))
          version = std::max(version, 18);
        if (endpoint.find("buffers"))
          version = std::max(version, 16);
      }
    if (payload.find("tasks"))
      version = std::max(version, 17);
    visit(visit, payload.at("body"));
  } else if (node.kind == NodeKind::Contract && !library::reserved(payload)) {
    if (auto *claim = payload.find("contract")) {
      visit(visit, claim->at("requires"));
      visit(visit, claim->at("ensures"));
    }
    if (auto *invariant = payload.find("invariant"))
      visit(visit, *invariant);
  } else if (node.kind == NodeKind::Test) {
    if (auto *predicate = payload.find("predicate"))
      visit(visit, *predicate);
  }
  return version;
}

bool serviceBundle(const Manifest &manifest) {
  return !manifest.transport.isNull() ||
         (!manifest.native.isNull() && manifest.native.find("options"));
}

Digest identity(std::string_view bytes) { return hash("package-artifact/1", bytes); }

Value header(const Library &library) {
  return Object{{"module", library.api.payload()},
                {"metadata", library.metadata},
                {"imports", library.imports}};
}

Library readHeader(const Value &input) {
  Library result{Module::parse(input.at("module")),
                 input.at("metadata").object(),
                 input.at("imports").object(),
                 {}};
  if (result.imports.size() > MaxMembers || input != header(result))
    throw Error("package", "invalid library header");
  return result;
}

void checkMember(NodeID id, const Node &node, const Manifest &manifest) {
  if (id == lockID() || id == manifest.module)
    throw Error("package_collision", "reserved package UUID", id.str());
  if (library::reserved(node.payload)) {
    if (library::is(node, library::Applicability)) {
      const auto &external = node.payload.at("external");
      // Check an inherited contract against its selected release in imports().
      bool forwarding = !manifest.nativeDependency.empty();
      if (!external.isNull() &&
          (forwarding ? !isNativeABI(external.at("abi"))
                      : ((!manifest.native.isNull() || isNativeABI(external.at("abi"))) &&
                         external != manifest.native)))
        throw Error("native_contract", "semantic and package trust boundaries differ",
                    id.str());
    }
    if (!library::isResolution(node) &&
        library::record(id, node.payload).revision == node.revision)
      return;
    throw Error("package", "invalid semantic library record", id.str());
  }
  switch (node.kind) {
  case NodeKind::Function:
  case NodeKind::Type:
  case NodeKind::Constant:
  case NodeKind::Test:
  case NodeKind::Contract:
  case NodeKind::Proof:
    return;
  default:
    throw Error("package", "invalid library member kind", id.str());
  }
}

// The artifact does not contain a lock, query results, objects or source paths.
// Its module stays scoped by the package name in a consuming application.
std::string artifact(const Manifest &manifest, const Library &library,
                     const Snapshot &snapshot) {
  if (library.members.empty() || library.members.size() > MaxMembers)
    throw Error("limit", "expected 1..65536 library members");
  if (!manifest.native.isNull())
    checkNativeMembers(snapshot, manifest, library);
  size_t remaining = MaxArtifactBytes;
  Object records;
  int version = BaseSemantics;
  bool semantic = false, generic = false;
  for (auto id : library.members) {
    auto &node = snapshot.at(id);
    checkMember(id, node, manifest);
    version = std::max(version, requiredSemantics(node));
    semantic |= library::reserved(node.payload);
    generic |= library::is(node, library::Generic);
    if (node.encodedBytes() > remaining)
      throw Error("limit", "package exceeds 16 MiB");
    remaining -= node.encodedBytes();
    records.emplace(id.str(), Array{decode(node.canonical()), node.bindingData()});
  }
  return encode(
      Object{{"format", !manifest.nativeDependency.empty() ? ForwardingArtifactFormat
                        : manifest.hasTypedOptions()       ? TypedOptionsArtifactFormat
                        : serviceBundle(manifest)          ? ServiceArtifactFormat
                        : !manifest.native.isNull()        ? NativeArtifactFormat
                        : generic                          ? GenericArtifactFormat
                        : semantic                         ? SemanticArtifactFormat
                                                           : ArtifactFormat},
             {"semantics", version},
             {"manifest", manifest.value()},
             {"header", header(library)},
             {"members", std::move(records)}});
}

using Labels = std::map<NodeID, std::map<std::string, Digest, std::less<>>>;
struct Exports {
  Labels functions, guarantees;
};

void addExports(Exports &exports, const Library &library) {
  for (const auto &[label, descriptor] : library.api.exports) {
    if (!library.members.contains(descriptor.target))
      throw Error("package_export", "an exported function must belong to its package",
                  descriptor.target.str());
    auto digest = hash("package-export/1", encode(descriptor.description()));
    for (const auto &[id, pin] : descriptor.contracts) {
      if (!library.members.contains(id))
        throw Error("package_export", "a guarantee must belong to its package", id.str());
      exports.guarantees[id].emplace(label, digest);
    }
    exports.functions[descriptor.target].emplace(label, digest);
  }
}

// Pin the entire public descriptor for both a call and a contract premise.
// A contract import in a semantic bundle must be explicitly published by
// the dependency. Private tests and unexported claims cannot cross this edge.
Object imports(const Snapshot &snapshot, const Manifest &manifest, const Library &library,
               const Installation &dependencies, const Exports &exports, bool packing) {
  if (!manifest.nativeDependency.empty())
    checkForwarding(snapshot, manifest, library, dependencies);
  Object expected;
  bool semantic = std::ranges::any_of(library.members, [&](auto id) {
    return library::is(snapshot.at(id), library::Implementation);
  });
  for (auto id : library.members) {
    const auto &node = snapshot.at(id);
    for (const auto &edge : node.dependencies) {
      auto target = edge.target;
      if (library.members.contains(target))
        continue;
      auto owner = dependencies.owners.find(target);
      bool call =
          node.kind == NodeKind::Function && edge.kind == DependencyKind::Implementation;
      bool projection = semantic && node.kind == NodeKind::Contract &&
                        node.payload.find("projection") &&
                        edge.kind == DependencyKind::Implementation;
      bool premise = semantic && node.kind == NodeKind::Contract &&
                     edge.kind == DependencyKind::Contract;
      const auto &published = premise ? exports.guarantees : exports.functions;
      auto names = published.find(target);
      if ((!call && !premise && !projection) || owner == dependencies.owners.end() ||
          !manifest.dependencies.contains(owner->second) || names == published.end())
        throw Error("package_private", "undeclared or private package dependency",
                    target.str());
      auto key = target.str();
      if (expected.contains(key))
        continue;
      auto name = names->second.begin();
      if (!packing) {
        auto pin = library.imports.find(key);
        if (pin == library.imports.end() ||
            (name = names->second.find(pin->second.at("export").string())) ==
                names->second.end())
          throw Error("package_import", "missing public package binding", key);
      }
      expected.emplace(key, Object{{"package", owner->second},
                                   {"export", name->first},
                                   {"interface", name->second.hex()}});
    }
  }
  return expected;
}

void checkConsumers(const Snapshot &snapshot, const Installation &installation,
                    const Exports &exports) {
  // Only pinned public guarantees and records of direct exports are visible
  // to downstream contracts and semantic resolution records respectively.
  std::set<NodeID> guarantees, strategies, descriptions, generics;
  for (const auto &[name, range] : installation.lock.root.dependencies)
    for (const auto &[key, item] : installation.libraries.at(name).api.exports) {
      for (auto &[contract, revision] : item.contracts)
        guarantees.insert(contract);
      for (auto edge : snapshot.incoming(item.target)) {
        auto it = installation.owners.find(edge.target);
        if (it == installation.owners.end() || it->second != name)
          continue;
        const auto &node = snapshot.at(edge.target);
        if (library::is(node, library::Generic) &&
            item.contracts.contains(NodeID::parse(node.payload.at("contract").string())))
          generics.insert(node.id);
        if (node.kind != NodeKind::Operation || !library::is(node, library::Implementation))
          continue;
        strategies.insert(node.id);
        for (auto field : {"capability", "specification"})
          descriptions.insert(NodeID::parse(node.payload.at(field).string()));
      }
    }
  for (const auto &[id, owner] : installation.owners)
    for (const auto &edge : snapshot.incoming(id)) {
      if (edge.target == lockID() || installation.owners.contains(edge.target))
        continue;
      const auto &consumer = snapshot.at(edge.target);
      if (installation.lock.root.dependencies.contains(owner) &&
          ((guarantees.contains(id) && consumer.kind == NodeKind::Contract &&
            edge.kind == DependencyKind::Contract) ||
           (generics.contains(id) && consumer.kind == NodeKind::Contract &&
            edge.kind == DependencyKind::Environment && consumer.payload.find("instance") &&
            consumer.payload.at("instance").at("generic") == id.str()) ||
           (strategies.contains(id) && library::isResolution(consumer) &&
            edge.kind == DependencyKind::Environment) ||
           (descriptions.contains(id) && (library::is(consumer, library::Implementation) ||
                                          library::is(consumer, library::Specification)))))
        continue;
      if (!installation.lock.root.dependencies.contains(owner) ||
          !exports.functions.contains(id))
        throw Error("package_private",
                    "application references a private or transitive binding", id.str());
    }
}

void validate(const Snapshot &snapshot, const Installation &result) {
  Exports exports;
  for (const auto &[name, library] : result.libraries)
    addExports(exports, library);
  size_t remaining = MaxInstallationBytes;
  for (const auto &[name, library] : result.libraries) {
    auto &release = result.lock.packages.at(name);
    auto &manifest = release.manifest;
    if (*manifest.module == lockID() || snapshot.find(*manifest.module))
      throw Error("package_collision", "library module UUID already in use",
                  manifest.module->str());
    auto bytes = artifact(manifest, library, snapshot);
    if (bytes.size() > remaining)
      throw Error("limit", "installed packages exceed 64 MiB");
    remaining -= bytes.size();
    if (identity(bytes) != release.digest)
      throw Error("package_digest", "installed bindings differ from locked artifact " + name);
    if (imports(snapshot, manifest, library, result, exports, false) != library.imports)
      throw Error("package_import", "changed public interface or imports for " + name);
    validateModule(snapshot, library.api.node(*manifest.module, library.metadata));
    auto local = [&](NodeID id) { return library.members.contains(id); };
    if (detail::componentMembers(snapshot, library.api, local) != library.members)
      throw Error("package_members", "unreachable or missing bindings in " + name);
  }
  checkConsumers(snapshot, result, exports);
}
} // namespace

NodeID lockID() {
  static const auto id = NodeID::named(internal::InstalledFormat);
  return id;
}

internal::Bundle internal::Bundle::read(std::string_view bytes) {
  auto data = decode(bytes);
  bool forwarding = data.at("format").string() == ForwardingArtifactFormat;
  bool typed = data.at("format").string() == TypedOptionsArtifactFormat;
  bool service = typed || data.at("format").string() == ServiceArtifactFormat;
  bool native = data.at("format").string() == NativeArtifactFormat;
  bool generic = data.at("format").string() == GenericArtifactFormat;
  bool semantic = generic || data.at("format").string() == SemanticArtifactFormat;
  auto version = data.at("semantics").integer();
  if (data.object().size() != 5 ||
      (!forwarding && !service && !native && !semantic &&
       data.at("format").string() != ArtifactFormat) ||
      version < BaseSemantics || version > SemanticsVersion)
    throw Error("package_format", "unsupported package format or language semantics");
  auto manifest = Manifest::parse(data.at("manifest"));
  if (!manifest.module || *manifest.module == lockID())
    throw Error("package", "expected a package export module");
  auto library = readHeader(data.at("header"));
  auto &members = data.at("members").object();
  if (members.empty() || members.size() > MaxMembers)
    throw Error("limit", "expected 1..65536 library members");
  Bindings nodes;
  int required = BaseSemantics;
  bool records = false, families = false;
  for (const auto &[key, record] : members) {
    auto id = NodeID::parse(key);
    const auto &item = record.array();
    if (item.size() != 2)
      throw Error("package_format", "invalid member record", key);
    auto node =
        std::make_shared<Node>(Node::fromBytes(id, encode(item.front()), item.back()));
    checkMember(id, *node, manifest);
    required = std::max(required, requiredSemantics(*node));
    records |= library::reserved(node->payload);
    families |= library::is(*node, library::Generic);
    nodes.emplace(id, std::move(node));
    library.members.insert(id);
  }
  Exports exports;
  addExports(exports, library);
  if (forwarding != !manifest.nativeDependency.empty() ||
      typed != manifest.hasTypedOptions() || service != serviceBundle(manifest) ||
      (!service && native != !manifest.native.isNull()) ||
      (!forwarding && !service && !native && (generic != families || semantic != records)) ||
      required != version || encode(data) != bytes)
    throw Error("package_format", "noncanonical package encoding");
  return {
      {std::move(manifest), identity(bytes)}, std::move(library), std::move(nodes), required};
}

Release Artifact::inspect(std::string_view bytes) {
  return internal::Bundle::read(bytes).release;
}

Artifact pack(const Snapshot &source, const Manifest &manifest) {
  (void)Manifest::parse(manifest.value());
  if (!manifest.module || *manifest.module == lockID())
    throw Error("package", "packing requires an export module");
  auto &module = source.at(*manifest.module);
  validateModule(source, module);
  auto dependencies = installed(source);
  if (!dependencies)
    dependencies.emplace(Installation{{manifest, {}}, {}, {}});
  // A package version can advance without changing its dependencies.
  Lockfile selected{manifest, dependencies->lock.packages};
  selected.validate();
  auto local = [&](NodeID id) { return !dependencies->owners.contains(id); };
  auto api = Module::parse(module.payload);
  Library library{api, module.metadata, {}, detail::componentMembers(source, api, local)};
  for (auto id : library.members)
    if (!local(id))
      throw Error("package_private", "cannot embed an installed dependency", id.str());
  Exports exports;
  for (auto &[name, dep] : dependencies->libraries)
    addExports(exports, dep);
  addExports(exports, library);
  library.imports = imports(source, manifest, library, *dependencies, exports, true);
  auto bytes = artifact(manifest, library, source);
  return {{manifest, identity(bytes)}, std::move(bytes)};
}

void internal::claim(Installation &result, std::string_view name, NodeID id) {
  if (result.owners.size() >= MaxMembers)
    throw Error("limit", "at most 65536 installed library bindings");
  if (id == lockID() || result.lock.root.module == id ||
      !result.owners.emplace(id, name).second)
    throw Error("package_collision", "package UUID already claimed", id.str());
}

Node internal::receipt(const Installation &state, int version) {
  Object libraries;
  for (const auto &[name, library] : state.libraries) {
    Array members;
    for (auto id : library.members)
      members.emplace_back(id.str());
    libraries.emplace(name,
                      Object{{"header", header(library)}, {"members", std::move(members)}});
  }
  std::vector<Dependency> edges;
  for (const auto &[id, owner] : state.owners)
    edges.push_back({id, DependencyKind::Environment});
  return Node(lockID(), NodeKind::Environment,
              Object{{"format", InstalledFormat},
                     {"semantics", version},
                     {"lock", state.lock.value()},
                     {"libraries", std::move(libraries)}},
              std::move(edges));
}

std::optional<Installation> installed(const Snapshot &snapshot) {
  const auto *node = snapshot.find(lockID());
  if (!node)
    return std::nullopt;
  const auto &data = node->payload;
  if (node->kind != NodeKind::Environment ||
      data.at("format").string() != internal::InstalledFormat ||
      data.at("semantics").integer() < BaseSemantics ||
      data.at("semantics").integer() > SemanticsVersion || !node->metadata.object().empty())
    throw Error("package_format", "invalid package installation", node->id.str());
  Installation result{Lockfile::parse(data.at("lock")), {}, {}};
  int version = BaseSemantics;
  const auto &libraries = data.at("libraries").object();
  if (libraries.size() != result.lock.packages.size() || result.lock.root.module == lockID())
    throw Error("lockfile", "inconsistent installed libraries");
  for (const auto &[name, entry] : libraries) {
    if (!result.lock.packages.contains(name))
      throw Error("lockfile", "unexpected library " + name);
    auto library = readHeader(entry.at("header"));
    for (const auto &member : entry.at("members").array()) {
      auto id = NodeID::parse(member.string());
      internal::claim(result, name, id);
      version = std::max(version, requiredSemantics(snapshot.at(id)));
      library.members.insert(id);
    }
    result.libraries.emplace(name, std::move(library));
  }
  if (internal::receipt(result, version).revision != node->revision)
    throw Error("lockfile", "noncanonical installation record or dependency edges");
  validate(snapshot, result);
  return result;
}

Object Installation::describe() const {
  Object entries;
  for (const auto &[name, library] : libraries)
    entries.emplace(name, Object{{"direct", lock.root.dependencies.contains(name)},
                                 {"interface", library.api.payload().at("interface")},
                                 {"members", library.members.size()},
                                 {"imports", library.imports}});
  return Object{{"installed", true},
                {"lock", lock.value()},
                {"lock_digest", lock.digest().hex()},
                {"libraries", std::move(entries)},
                {"bindings", owners.size()}};
}
} // namespace graphc::packages
