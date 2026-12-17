#include "../Verification/Component.h"
#include "Internal.h"

namespace graphc::packages {
namespace {
using namespace internal;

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
  size_t remaining = MaxArtifactBytes;
  Object records;
  for (auto id : library.members) {
    auto &node = snapshot.at(id);
    checkMember(id, node, manifest);
    if (node.encodedBytes() > remaining)
      throw Error("limit", "package exceeds 16 MiB");
    remaining -= node.encodedBytes();
    records.emplace(id.str(), Array{decode(node.canonical()), node.bindingData()});
  }
  return encode(Object{{"format", ArtifactFormat},
                       {"semantics", SemanticsVersion},
                       {"manifest", manifest.value()},
                       {"header", header(library)},
                       {"members", std::move(records)}});
}

using Exports = std::map<NodeID, std::map<std::string, Digest, std::less<>>>;

void addExports(Exports &exports, const Library &library) {
  for (const auto &[label, descriptor] : library.api.exports) {
    if (!library.members.contains(descriptor.target))
      throw Error("package_export", "an exported function must belong to its package",
                  descriptor.target.str());
    for (const auto &[id, pin] : descriptor.contracts)
      if (!library.members.contains(id))
        throw Error("package_export", "a guarantee must belong to its package", id.str());
    exports[descriptor.target].emplace(
        label, hash("package-export/1", encode(descriptor.description())));
  }
}

// Only function calls cross library boundaries. Record the reviewed public
// label, function UUID and full ABI with guarantee revisions in the importer.
Object imports(const Snapshot &snapshot, const Manifest &manifest, const Library &library,
               const Installation &dependencies, const Exports &exports, bool packing) {
  Object expected;
  for (auto id : library.members) {
    const auto &node = snapshot.at(id);
    for (const auto &edge : node.dependencies) {
      auto target = edge.target;
      if (library.members.contains(target))
        continue;
      auto owner = dependencies.owners.find(target);
      auto names = exports.find(target);
      if (node.kind != NodeKind::Function || edge.kind != DependencyKind::Implementation ||
          owner == dependencies.owners.end() ||
          !manifest.dependencies.contains(owner->second) || names == exports.end())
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
  for (const auto &[id, owner] : installation.owners)
    for (const auto &edge : snapshot.incoming(id)) {
      if (edge.target == lockID() || installation.owners.contains(edge.target))
        continue;
      if (!installation.lock.root.dependencies.contains(owner) || !exports.contains(id))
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
  if (data.object().size() != 5 || data.at("format").string() != ArtifactFormat ||
      data.at("semantics").integer() != SemanticsVersion)
    throw Error("package_format", "unsupported package format or language semantics");
  auto manifest = Manifest::parse(data.at("manifest"));
  if (!manifest.module || *manifest.module == lockID())
    throw Error("package", "expected a package export module");
  auto library = readHeader(data.at("header"));
  auto &members = data.at("members").object();
  if (members.empty() || members.size() > MaxMembers)
    throw Error("limit", "expected 1..65536 library members");
  Bindings nodes;
  for (const auto &[key, record] : members) {
    auto id = NodeID::parse(key);
    const auto &item = record.array();
    if (item.size() != 2)
      throw Error("package_format", "invalid member record", key);
    auto node =
        std::make_shared<Node>(Node::fromBytes(id, encode(item.front()), item.back()));
    checkMember(id, *node, manifest);
    nodes.emplace(id, std::move(node));
    library.members.insert(id);
  }
  Exports exports;
  addExports(exports, library);
  if (encode(data) != bytes)
    throw Error("package_format", "noncanonical package encoding");
  return {{std::move(manifest), identity(bytes)}, std::move(library), std::move(nodes)};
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

Node internal::receipt(const Installation &state) {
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
                     {"semantics", SemanticsVersion},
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
      data.at("semantics").integer() != SemanticsVersion || !node->metadata.object().empty())
    throw Error("package_format", "invalid package installation", node->id.str());
  Installation result{Lockfile::parse(data.at("lock")), {}, {}};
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
      library.members.insert(id);
    }
    result.libraries.emplace(name, std::move(library));
  }
  if (internal::receipt(result).revision != node->revision)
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
