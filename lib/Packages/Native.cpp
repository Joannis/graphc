#include "graphc/Packages/Native.h"
#include "../Graph/Operands.h"
#include "../Runtime/Native.h"
#include "Internal.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Verification/Library.h"
#include <algorithm>
#include <set>

namespace graphc::packages {
Type nativeHandle() {
  return Type::record({{"generation", Type::U64}, {"nonce", Type::U64}});
}

namespace {
using host::Import;
using host::Ownership;
using Imports = std::map<std::string, Import, std::less<>>;

void require(bool ok, std::string message) {
  if (!ok)
    throw Error("native_contract", std::move(message));
}

// The version appears in a generated C string. Free text and graph metadata
// stay in the review record and never enter a compiler or linker argument.
bool version(std::string_view text) {
  return !text.empty() && text.size() <= 63 && std::ranges::all_of(text, [](char c) {
    return ('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z') || ('0' <= c && c <= '9') ||
           c == '.' || c == '+' || c == '-' || c == '_';
  });
}

template <class Check> void labels(const Value &list, bool optional, Check valid) {
  const auto &items = list.array();
  require((optional || !items.empty()) && items.size() <= 32, "invalid descriptor count");
  std::set<std::string_view> unique;
  for (const auto &item : items)
    require(valid(item.string()) && unique.insert(item.string()).second,
            "invalid or repeated descriptor");
}

Imports imports(const Value &contract) try {
  require(contract.object().size() == 6 && contract.at("abi") == NativeABI &&
              Type::validLabel(contract.at("library").string()) &&
              version(contract.at("version").string()),
          "expected graphc.native/1, library, version, targets, assumptions and operations");
  auto targets = Target::triples();
  labels(contract.at("targets"), false, [&](const std::string &name) {
    return std::ranges::find(targets, Value(name)) != targets.end();
  });
  labels(contract.at("assumptions"), false, [](const std::string &text) {
    return !text.empty() && text.size() <= 256 && text.find('\0') == std::string::npos;
  });
  auto &operations = contract.at("operations").object();
  require(!operations.empty() && operations.size() <= MaxCapabilities,
          "expected 1..32 native operations");
  Imports result;
  std::set<std::string> created;
  for (const auto &[name, value] : operations) {
    require(validCapability(name) && value.object().size() == 3,
            "invalid native operation or fields");
    labels(value.at("effects"), true, validCapability);
    const auto &abi = value.at("interface");
    auto sig = CallInterface::parse(abi);
    require(!sig.hasCollections() && sig.value() == abi,
            "expected a concrete inline native interface");
    auto &ownership = value.at("ownership");
    Ownership use = Ownership::Value;
    std::string resource;
    if (ownership != "value") {
      resource = ownership.at("resource").string();
      require(ownership.object().size() == 2 && Type::validLabel(resource),
              "invalid native resource declaration");
      auto &mode = ownership.at("mode").string();
      if (mode == "create") {
        require(sig.result == nativeHandle(), "creation must return a native handle");
        use = Ownership::Create;
        created.insert(resource);
      } else {
        require(!sig.parameters.empty() && sig.parameters[0] == nativeHandle(),
                "borrow and release require a leading native handle");
        if (mode == "borrow")
          use = Ownership::Borrow;
        else {
          require(mode == "release" && sig.parameters.size() == 1 && sig.result == Type::Bool,
                  "expected borrow or a unary release returning bool");
          use = Ownership::Release;
        }
      }
    }
    result.emplace(name, Import{std::move(sig), use, std::move(resource)});
  }
  for (const auto &[name, op] : result)
    require(op.resource.empty() || created.contains(op.resource),
            "resource has no creator in this contract: " + name);
  return result;
} catch (const Error &error) {
  if (error.code == "native_contract")
    throw;
  throw Error("native_contract", "invalid native contract fields or signature");
}

// Match the source preorder used by lowering and by the replay broker. Only
// expression operands count. Literal data cannot introduce a dispatch site.
template <class Visit> void eachCall(const Node &node, const Visit &visit) {
  size_t site = 0;
  auto walk = [&](auto &self, const Value &expr, size_t depth) -> void {
    if (++site > MaxExpressionOperations || depth > MaxExpressionDepth)
      throw Error("limit", "native call site traversal exceeds the expression limit",
                  node.id.str());
    auto *args = std::get_if<Array>(&expr.data);
    if (!args || args->empty())
      return;
    if (args->front() == "external") {
      if (args->size() < 2)
        throw Error("capability", "missing operation name", node.id.str());
      visit(site, (*args)[1].string());
    }
    detail::eachOperand(expr, [&](const Value &child, size_t, std::string_view) {
      self(self, child, depth + 1);
    });
  };
  walk(walk, node.payload.at("body"), 0);
}

void authorize(bool ok, std::string why) {
  if (!ok)
    throw Error("capability_denied", std::move(why));
}

struct Selection {
  host::NativePlan plan{};
  Object receipt;
  std::map<std::string, std::string, std::less<>> owners;
};

// Only the explicit operator document can supply adapter bytes or library
// names. A pinned package contributes data describing its trust boundary.
Selection select(const Value &document, const Target &target, const Installation *installed,
                 const Capabilities &required) try {
  if (document.object().size() != 4 || document.at("format") != NativeLinks)
    throw Error("native_links", "expected graphc.native-links/1");
  if (!target.isNative() || document.at("target") != target.triple)
    throw Error("target", "native links must select the exact host target");
  auto &adapters = document.at("bindings").object();
  auto resources = document.at("max_resources").unsignedInteger();
  if (adapters.empty() || adapters.size() > MaxCapabilities || resources > MaxNativeResources)
    throw Error("native_links", "expected 1..32 bindings and 0..64 resources");
  Selection selection;
  auto &plan = selection.plan;
  plan.maxResources = static_cast<unsigned>(resources);
  Object pinned;
  // Operations sharing a resource domain must use the same provider table,
  // even when an operator supplies multiple objects for one library.
  std::map<std::pair<Digest, std::string>, std::string> providers;
  size_t remaining = MaxInstallationBytes;
  for (const auto &[id, binding] : adapters) {
    auto *contract = binding.find("contract");
    if (!Type::validLabel(id) || binding.object().size() != (contract ? 5 : 6))
      throw Error("native_links", "invalid adapter identifier or fields");
    std::string package;
    auto verified = binding.object();
    verified.erase("object");
    if (!contract) {
      package = binding.at("package").string();
      authorize(installed && installed->lock.packages.contains(package),
                "native binding needs an installed package");
      auto &release = installed->lock.packages.at(package);
      authorize(binding.at("digest") == release.digest.hex(),
                "native package pin differs from installed release: " + package);
      contract = &release.manifest.native;
      authorize(!contract->isNull(), "package declares no native trust boundary: " + package);
      verified["contract"] = *contract;
      verified["package_version"] = release.manifest.version.str();
    }
    auto declarations = imports(*contract);
    auto domain = hash("native-contract/1", encode(*contract));
    auto &targets = contract->at("targets").array();
    if (std::ranges::find(targets, Value(target.triple)) == targets.end())
      throw Error("target", "native contract excludes the host target");
    const auto &grants = binding.at("grants").object();
    if (grants.empty() || grants.size() > MaxCapabilities)
      throw Error("native_links", "expected 1..32 grants per adapter");
    for (const auto &[name, value] : grants) {
      auto decl = declarations.find(name);
      auto requested = required.find(name);
      authorize(requested != required.end() && decl != declarations.end() &&
                    decl->second.signature == requested->second,
                "grant does not match the entry and native contract: " + name);
      auto maximum = value.unsignedInteger();
      if (!maximum || maximum > protocol::MaxCalls)
        throw Error("native_links", "expected 1..256 calls per operation");
      authorize(selection.owners.emplace(name, package).second,
                "ambiguous native grant: " + name);
      if (decl->second.ownership != Ownership::Value) {
        authorize(resources > 0, "native resources disabled");
        auto key = std::make_pair(domain, decl->second.resource);
        authorize(providers.emplace(key, id).first->second == id,
                  "native resource split across adapters: " + name);
      }
      plan.bindings.emplace(name,
                            host::Binding{decl->second, id, contract->at("library").string(),
                                          contract->at("version").string(),
                                          static_cast<unsigned>(maximum)});
    }
    auto &libraries = binding.at("libraries").array();
    if (libraries.size() > 16)
      throw Error("native_links", "too many native link libraries");
    for (const auto &lib : libraries) {
      auto &name = lib.string();
      if (!Type::validLabel(name) && name != "c++" && name != "stdc++")
        throw Error("native_links", "expected a system library name");
      plan.libraries.push_back(name);
    }
    auto bytes = host::readAdapter(binding.at("object").string(),
                                   Digest::parse(binding.at("sha256").string()));
    if (bytes.size() > remaining)
      throw Error("limit", "native adapters exceed 64 MiB");
    remaining -= bytes.size();
    plan.objects.push_back(std::move(bytes));
    pinned.emplace(id, std::move(verified));
  }
  for (const auto &[name, _] : required)
    authorize(plan.bindings.contains(name), "missing native grant: " + name);
  selection.receipt = Object{{"format", NativeResolution},
                             {"target", target.identity()},
                             {"max_calls", protocol::MaxCalls},
                             {"max_resources", resources},
                             {"bindings", std::move(pinned)}};
  return selection;
} catch (const Error &error) {
  if (error.code == "type" || error.code == "missing_field" || error.code == "range" ||
      error.code == "digest")
    throw Error("native_links", "invalid native link configuration");
  throw;
}

// Treat native ABI assumptions as part of the selected implementation.
// A launcher cannot use an equally shaped operation from a different ABI.
template <class Visit>
void boundaries(const Snapshot &snapshot, NodeID subject, const Visit &visit) {
  for (auto edge : snapshot.incoming(subject)) {
    const auto &impl = snapshot.at(edge.target);
    if (!library::is(impl, library::Implementation))
      continue;
    const auto &app = snapshot.at(NodeID::parse(impl.payload.at("applicability").string()));
    const auto &external = app.payload.at("external");
    if (!external.isNull())
      visit(external);
  }
}
} // namespace

void checkProviderExecution(const Snapshot &snapshot, NodeID entry) {
  auto installation = installed(snapshot);
  std::set<NodeID> visited;
  std::vector<NodeID> work{entry};
  while (!work.empty()) {
    auto subject = work.back();
    work.pop_back();
    if (!visited.insert(subject).second ||
        readSignature(snapshot, subject).capabilities.empty())
      continue;
    if (installation && installation->owners.contains(subject)) {
      auto &name = installation->owners.at(subject);
      authorize(installation->lock.packages.at(name).manifest.native.isNull(),
                "native package needs a linked adapter: " + name);
    }
    boundaries(snapshot, subject, [](const Value &external) {
      authorize(external.at("abi") != NativeABI, "a native binding requires --native");
    });
    for (auto edge : snapshot.at(subject).dependencies)
      if (edge.kind == DependencyKind::Implementation)
        work.push_back(edge.target);
  }
}

void validateNativeContract(const Value &contract) { (void)imports(contract); }

void internal::checkNativeMembers(const Snapshot &snapshot, const Manifest &manifest,
                                  const Library &library) {
  auto declared = imports(manifest.native);
  std::set<std::string> used;
  for (auto id : library.members) {
    const auto &node = snapshot.at(id);
    if (node.kind != NodeKind::Function)
      continue;
    auto sig = readSignature(snapshot, id);
    eachCall(node, [&](size_t, const std::string &name) {
      auto found = declared.find(name);
      if (found == declared.end() || !sig.capabilities.contains(name) ||
          sig.capabilities.at(name) != found->second.signature)
        throw Error("native_contract", "missing or incompatible native operation " + name,
                    id.str());
      used.insert(name);
    });
  }
  require(used.size() == declared.size(), "native operation has no package call site");
}

NativeBuild linkNative(const Snapshot &source, const Snapshot &program, NodeID entry,
                       std::span<const CompiledUnit> units, const Target &target,
                       const Value &links, const std::filesystem::path &destination,
                       bool service, size_t memoryBytes) {
  auto required = readSignature(program, entry).capabilities;
  if (required.empty())
    throw Error("capability", "entry has no native requirements", entry.str());
  auto installation = installed(source);
  std::set<NodeID> reachable;
  for (auto &unit : units)
    reachable.insert(unit.id);
  for (auto id : program.select({NodeKind::Environment})) {
    auto &node = program.at(id);
    if (!library::isResolution(node))
      continue;
    auto wrapper = NodeID::parse(node.payload.at("entry").string());
    if (reachable.contains(wrapper) &&
        !readSignature(program, wrapper).capabilities.empty()) {
      auto *mode = node.payload.at("request").find("external");
      authorize(mode && *mode == "native", "resolution does not admit native execution");
    }
  }
  auto selection = select(links, target, installation ? &*installation : nullptr, required);
  auto &plan = selection.plan;
  for (const auto &unit : units) {
    const auto &node = program.at(unit.id);
    if (source.at(unit.id).revision != node.revision)
      throw Error("native_contract", "program differs from selected package source",
                  unit.id.str());
    boundaries(program, unit.id, [&](const Value &external) {
      authorize(external.at("abi") == NativeABI, "provider implementation requires a worker");
      auto sig = readSignature(program, unit.id);
      for (const auto &[name, _] : sig.capabilities) {
        auto binding = plan.bindings.find(name);
        authorize(
            binding != plan.bindings.end() &&
                selection.receipt.at("bindings").at(binding->second.adapter).at("contract") ==
                    external,
            "native binding conflicts with semantic assumptions: " + name);
      }
    });
    std::string owner;
    if (installation && installation->owners.contains(unit.id))
      owner = installation->owners.at(unit.id);
    eachCall(node, [&](size_t site, const std::string &name) {
      auto it = selection.owners.find(name);
      authorize(it != selection.owners.end() && it->second == owner,
                "native operation is outside its authorized package: " + name);
      if (plan.sites.size() >= 65536)
        throw Error("limit", "too many native dispatch sites");
      plan.sites.push_back({unit.id, site, name});
    });
  }
  auto &receipt = selection.receipt;
  receipt["entry"] = entry.str();
  receipt["service"] = service;
  receipt["digest"] = hash("native-resolution/1", encode(receipt)).hex();
  return {host::linkBound(program, entry, units, plan, destination, service, memoryBytes),
          std::move(receipt)};
}
} // namespace graphc::packages
