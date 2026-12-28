#include "graphc/Packages/Native.h"
#include "../Graph/Operands.h"
#include "../Runtime/Native.h"
#include "Internal.h"
#include "NativeImports.h"
#include "Wrappers.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Verification/Library.h"
#include <algorithm>
#include <llvm/TargetParser/Triple.h>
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

// Names and kinds enter the standalone host as C string constants. Keep
// the original path-only contract for every untyped option and transport.
host::NativeOption launchOption(const Value &item, bool typed) {
  if (!typed || std::holds_alternative<std::string>(item.data))
    return {item.string(), "path"};
  const auto &kind = item.at("kind").string();
  require(item.object().size() == 2 && (kind == "environment" || kind == "hostname" ||
                                        kind == "address" || kind == "port"),
          "expected a named environment, hostname, address or port option");
  return {item.at("name").string(), kind};
}

void boundary(const Value &contract) {
  require(Type::validLabel(contract.at("library").string()) &&
              version(contract.at("version").string()),
          "invalid adapter library or version");
  auto targets = adapterTargets();
  labels(contract.at("targets"), false, [&](const std::string &name) {
    require(std::ranges::find(targets, Value(name)) != targets.end(),
            "target does not support native adapters: " + name);
    return true;
  });
  labels(contract.at("assumptions"), false, [](const std::string &text) {
    return !text.empty() && text.size() <= 256 && text.find('\0') == std::string::npos;
  });
  if (auto *options = contract.find("options")) {
    auto &list = options->array();
    require(!list.empty() && list.size() <= 32, "invalid option count");
    std::set<std::string> names;
    for (const auto &item : list) {
      auto option = launchOption(item, isNativeABI(contract.at("abi")));
      require(Type::validLabel(option.name) && names.insert(option.name).second,
              "invalid or repeated launch option");
    }
  }
}

Imports imports(const Value &contract) try {
  require(contract.object().size() == (contract.find("options") ? 7 : 6) &&
              isNativeABI(contract.at("abi")),
          "expected graphc.native/1 or /2, library, version, targets, assumptions and "
          "operations");
  auto v2 = contract.at("abi") == BufferedNativeABI;
  boundary(contract);
  auto &operations = contract.at("operations").object();
  require(!operations.empty() && operations.size() <= MaxCapabilities,
          "expected 1..32 native operations");
  internal::checkWrappers(operations);
  Imports result;
  std::set<std::string> created;
  for (const auto &[name, value] : operations) {
    auto *policy = value.find("obligations");
    require(validCapability(name) &&
                value.object().size() ==
                    3 + size_t(policy != nullptr) + size_t(value.find("wrapper") != nullptr),
            "invalid native operation or fields");
    labels(value.at("effects"), true, validCapability);
    const auto &abi = value.at("interface");
    auto sig = CallInterface::external(abi);
    if (policy)
      validateOperation(*policy, sig);
    require((v2 || !sig.buffers) && sig.value() == abi,
            "expected a concrete interface, with graphc.native/2 for buffer transfers");
    auto &ownership = value.at("ownership");
    Ownership use = Ownership::Value;
    std::string resource;
    if (ownership != "value") {
      resource = ownership.at("resource").string();
      require(ownership.object().size() ==
                      2 + size_t(ownership.find("protocol") != nullptr) &&
                  Type::validLabel(resource),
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
    if (policy && policy->at("effect") == "protocol_write")
      require(use == Ownership::Borrow, "protocol write must borrow a native resource");
    result.emplace(name, Import{std::move(sig), use, std::move(resource), v2});
    if (use != Ownership::Value) {
      if (auto *protocol = ownership.find("protocol")) {
        require(protocol->object().size() == 2 && protocol->at("format") == ResourceProtocol,
                "expected graphc.resource/1 with rules");
        auto &rules = protocol->at("rules");
        host::validateProtocol(name, result.at(name), rules);
        if (rules.find("retain"))
          require(std::ranges::find(value.at("effects").array(), Value("random.read")) !=
                      value.at("effects").array().end(),
                  "retaining a shared ticket requires random.read");
      }
    }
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

// Paths in the operator document have no source in the semantic graph.
// The linked adapters share a namespace for option names and system libraries.
void stageAdapter(host::NativePlan &plan, const Value &binding, const Value &contract,
                  const Target &target, bool extended, size_t &remaining) {
  auto &targets = contract.at("targets").array();
  if (std::ranges::find(targets, Value(target.triple)) == targets.end())
    throw Error("target", "native contract excludes the host target");
  if (auto *options = contract.find("options")) {
    if (!extended)
      throw Error("native_links", "native launch options require graphc.native-links/2");
    for (const auto &item : options->array()) {
      auto option = launchOption(item, isNativeABI(contract.at("abi")));
      if (plan.options.size() == MaxNativeOptions ||
          std::ranges::find(plan.options, option.name, &host::NativeOption::name) !=
              plan.options.end())
        throw Error("native_links", "too many options or ambiguous launch option");
      plan.options.push_back(std::move(option));
    }
  }
  if (extended) {
    auto &directories = binding.at("library_dirs").array();
    if (directories.size() > 8)
      throw Error("native_links", "too many library directories");
    for (const auto &dir : directories) {
      auto &path = dir.string();
      std::error_code ec;
      if (!path.starts_with('/') || path.size() > 4096 ||
          path.find('\0') != std::string::npos || !std::filesystem::is_directory(path, ec))
        throw Error("native_links", "expected an absolute system library directory");
      plan.libraryDirectories.push_back(path);
    }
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
  internal::checkNativeImports(contract, bytes);
  plan.objects.push_back(std::move(bytes));
}

const Release &pinnedRelease(const Installation *installed, const Value &binding) {
  auto &name = binding.at("package").string();
  authorize(installed && installed->lock.packages.contains(name),
            "native binding needs an installed package");
  auto &release = installed->lock.packages.at(name);
  authorize(binding.at("digest") == release.digest.hex(),
            "native package pin differs from installed release: " + name);
  return release;
}

// Only the explicit operator document can supply adapter bytes or library
// names. A pinned package contributes data describing its trust boundary.
Selection select(const Value &document, const Target &target, const Installation *installed,
                 const Capabilities &required, bool service) try {
  bool approved = document.at("format") == ObligationLinks;
  bool strict = approved || document.at("format") == ResourceLinks;
  bool extended = strict || document.at("format") == ServiceLinks;
  if (document.object().size() != (approved   ? 9
                                   : strict   ? 6
                                   : extended ? 5
                                              : 4) ||
      (!extended && document.at("format") != NativeLinks))
    throw Error("native_links",
                "expected graphc.native-links/1, /2, graphc.resource-links/1 or "
                "graphc.obligation-links/1");
  if (!target.isNative() || document.at("target") != target.triple)
    throw Error("target", "native links must select the exact host target");
  auto &adapters = document.at("bindings").object();
  auto resources = document.at("max_resources").unsignedInteger();
  bool transport = extended && !document.at("transport").isNull();
  if (transport && !service)
    throw Error("native_links", "a transport requires --service");
  if (required.empty() && !transport)
    throw Error("capability", "entry has no native requirements");
  if ((adapters.empty() && !transport) || adapters.size() > MaxCapabilities ||
      resources > MaxNativeResources)
    throw Error("native_links", "expected at most 32 bindings and 0..64 resources");
  Selection selection;
  auto &plan = selection.plan;
  plan.maxResources = static_cast<unsigned>(resources);
  Object pinned;
  std::map<std::pair<Digest, std::string>, std::string> providers;
  size_t remaining = MaxInstallationBytes;
  for (const auto &[id, binding] : adapters) {
    auto *contract = binding.find("contract");
    if (!Type::validLabel(id) ||
        binding.object().size() != size_t((contract ? 5 : 6) + extended))
      throw Error("native_links", "invalid adapter identifier or fields");
    std::string package;
    auto verified = binding.object();
    verified.erase("object");
    if (!contract) {
      auto &release = pinnedRelease(installed, binding);
      package = release.manifest.name;
      contract = &release.manifest.native;
      authorize(!contract->isNull(), "package declares no native trust boundary: " + package);
      verified["contract"] = *contract;
      verified["package_version"] = release.manifest.version.str();
    }
    auto declarations = imports(*contract);
    auto domain = hash("native-contract/1", encode(*contract));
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
    stageAdapter(plan, binding, *contract, target, extended, remaining);
    pinned.emplace(id, std::move(verified));
  }
  for (const auto &[name, _] : required)
    authorize(plan.bindings.contains(name), "missing native grant: " + name);
  auto format = plan.hasTypedOptions() ? TypedOptionsResolution
                : extended             ? ServiceResolution
                                       : NativeResolution;
  selection.receipt = Object{{"format", format},
                             {"target", target.identity()},
                             {"max_calls", protocol::MaxCalls},
                             {"max_resources", resources},
                             {"bindings", std::move(pinned)}};
  if (extended)
    selection.receipt["transport"] = Value{};
  if (transport) {
    const auto &binding = document.at("transport");
    if (binding.object().size() != 6)
      throw Error("native_links", "invalid transport binding fields");
    const auto &release = pinnedRelease(installed, binding);
    auto &contract = release.manifest.transport;
    authorize(!contract.isNull(), "package has no transport contract");
    validateTransportContract(contract);
    auto &cap = contract.at("capability").string();
    authorize(!required.contains(cap), "ambiguous transport grant: " + cap);
    stageAdapter(plan, binding, contract, target, true, remaining);
    plan.transport = host::Transport{cap, contract.at("library").string(),
                                     contract.at("version").string()};
    auto record = binding.object();
    record.erase("object");
    record["contract"] = contract;
    record["package_version"] = release.manifest.version.str();
    selection.receipt["transport"] = std::move(record);
  }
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
      authorize(!isNativeABI(external.at("abi")), "a native binding requires --native");
    });
    for (auto edge : snapshot.at(subject).dependencies)
      if (edge.kind == DependencyKind::Implementation)
        work.push_back(edge.target);
  }
}

Array adapterTargets() {
  auto targets = Target::triples();
  std::erase_if(targets,
                [](const Value &name) { return llvm::Triple(name.string()).isiOS(); });
  return targets;
}

void validateNativeContract(const Value &contract) { (void)imports(contract); }

// Detached source applications can already check every package-owned
// handle. Direct host calls only acquire their semantics at native link.
bool checkApplicationResources(const Snapshot &snapshot, const Installation &installation,
                               NodeID entry, bool service, Object *operations,
                               bool requirePinnedSites) {
  host::NativePlan plan{};
  plan.maxResources = MaxNativeResources;
  for (auto &[key, sig] : readSignature(snapshot, entry).capabilities)
    plan.bindings.emplace(key,
                          host::Binding{{sig, Ownership::Value, {}, false}, {}, {}, {}, 0});
  if (plan.bindings.empty())
    return false;
  std::set<NodeID> visited;
  std::vector<NodeID> work{entry};
  Object rules;
  bool any = false;
  while (!work.empty()) {
    auto id = work.back();
    work.pop_back();
    if (!visited.insert(id).second || readSignature(snapshot, id).capabilities.empty())
      continue;
    auto owner = installation.owners.find(id);
    auto *contract = owner == installation.owners.end()
                         ? nullptr
                         : &installation.lock.packages.at(owner->second).manifest.native;
    std::optional<Imports> declared;
    eachCall(snapshot.at(id), [&](size_t, const std::string &name) {
      if (!contract || contract->isNull()) {
        if (requirePinnedSites)
          throw Error("resource_unknown", "unbound resource site " + name, id.str());
        return;
      }
      if (!declared)
        declared = imports(*contract);
      auto &binding = plan.bindings.at(name);
      if (!binding.adapter.empty() && binding.adapter != owner->second)
        throw Error("resource_protocol", "conflicting resource domains for " + name);
      binding.operation = declared->at(name);
      binding.adapter = owner->second;
      if (auto *pinned = contract->at("operations").at(name).find("obligations")) {
        if (!operations ||
            (!operations->emplace(name, *pinned).second && operations->at(name) != *pinned))
          throw Error("obligation_policy",
                      "graphc.app/2 must honor the pinned policy for " + name);
      }
      if (binding.operation.ownership == Ownership::Value)
        return;
      any = true;
      auto &use = contract->at("operations").at(name).at("ownership");
      if (auto *p = use.find("protocol"))
        rules[name] = p->at("rules");
    });
    for (auto edge : snapshot.at(id).dependencies)
      if (edge.kind == DependencyKind::Implementation)
        work.push_back(edge.target);
  }
  if (any)
    host::checkLifetimes(snapshot, entry, plan, rules, service);
  return any;
}

void validateTransportContract(const Value &contract) try {
  auto *wrappers = contract.find("wrappers");
  if (wrappers)
    internal::checkTransportWrappers(*wrappers);
  require(contract.object().size() == 8 + size_t(wrappers != nullptr) &&
              contract.at("abi") == TransportABI &&
              validCapability(contract.at("capability").string()),
          "expected graphc.transport/1 with an explicit transport capability");
  boundary(contract);
  (void)contract.at("options").array();
  labels(contract.at("effects"), false, validCapability);
} catch (const Error &error) {
  if (error.code == "native_contract")
    throw;
  throw Error("native_contract", "invalid transport contract fields");
}

void internal::checkNativeMembers(const Snapshot &snapshot, const Manifest &manifest,
                                  const Library &library) {
  auto declared = imports(manifest.native);
  WrapperSites sites;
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
      sites.check(node, sig, name, manifest.native.at("operations").at(name));
      used.insert(name);
    });
  }
  require(used.size() == declared.size(), "native operation has no package call site");
}

// A wrapper owns no native sites. Its semantic records must describe the
// actual provider, including options, resource lifetimes and assumptions.
// Check this on each resolved graph, independent of how it was authored.
void internal::checkForwarding(const Snapshot &snapshot, const Manifest &manifest,
                               const Library &wrapper, const Installation &dependencies) {
  const auto &name = manifest.nativeDependency;
  auto provider = dependencies.lock.packages.find(name);
  require(provider != dependencies.lock.packages.end() &&
              !provider->second.manifest.native.isNull(),
          "expected a direct native provider " + name);
  const auto &boundary = provider->second.manifest.native;
  auto declared = imports(boundary);
  bool forwarded = false;
  for (auto id : wrapper.members) {
    const auto &node = snapshot.at(id);
    if (library::is(node, library::Applicability)) {
      auto &contract = node.payload.at("external");
      require(contract.isNull() || contract == boundary,
              "inherited boundary differs from the selected provider " + name);
    }
    if (node.kind != NodeKind::Function)
      continue;
    eachCall(node, [&](size_t, const std::string &) {
      throw Error("native_contract", "a forwarding package cannot own native sites",
                  id.str());
    });
    for (auto &edge : node.dependencies) {
      if (edge.kind != DependencyKind::Implementation ||
          wrapper.members.contains(edge.target))
        continue;
      auto sig = readSignature(snapshot, edge.target);
      if (sig.capabilities.empty())
        continue;
      auto owner = dependencies.owners.find(edge.target);
      require(owner != dependencies.owners.end() && owner->second == name,
              "native call must use the declared provider " + name);
      for (auto &[operation, signature] : sig.capabilities) {
        auto it = declared.find(operation);
        require(it != declared.end() && it->second.signature == signature,
                "provider has no matching site for " + operation);
      }
      forwarded = true;
    }
  }
  require(forwarded, "unused native dependency " + name);
}

NativeBuild linkNative(const Snapshot &source, Engine &engine, NodeID entry,
                       std::span<const CompiledUnit> units, const Target &target,
                       const Value &links, const std::filesystem::path &destination,
                       bool service, size_t memoryBytes, bool application,
                       const Value *policy, const Value &adapterPolicy, const Probe &probe,
                       Object *linkReceipt) {
  const auto &program = engine.view();
  bool approved = links.at("format") == ObligationLinks;
  auto installation = installed(source);
  const auto &declared = approved ? links.at("obligations") : policy ? *policy : Value{};
  if (bindClassifications(source, installation ? &*installation : nullptr, entry, declared) !=
      declared)
    throw Error("obligation_policy", "link is missing pinned export classifications");
  if (service && !declared.isNull())
    checkStateClassification(declared);
  if (approved) {
    const auto &rules = links.at("obligations");
    if (links.at("entry") != entry.str() ||
        links.at("policy") != obligationDigest(rules).hex() ||
        (application && (!policy || *policy != rules)))
      throw Error("obligation_policy", "entry or policy differs from operator approval");
    // Checked source builds have already analyzed this exact policy.
    // A snapshot build has no source descriptor and must repeat the analysis.
    if (!application) {
      Array outstanding;
      (void)checkObligations(engine, entry, rules, outstanding, &source);
    }
    policy = &rules;
  }
  auto required = readSignature(program, entry).capabilities;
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
      if (auto *recovery = node.payload.at("request").find("recovery"))
        if (!policy || *policy != *recovery || entry != wrapper)
          throw Error("obligation_policy",
                      "checked composition requires its approved entry and policy",
                      wrapper.str());
    }
  }
  auto selection =
      select(links, target, installation ? &*installation : nullptr, required, service);
  auto &plan = selection.plan;
  internal::WrapperSites sites;
  for (const auto &unit : units) {
    const auto &node = program.at(unit.id);
    if (source.at(unit.id).revision != node.revision)
      throw Error("native_contract", "program differs from selected package source",
                  unit.id.str());
    boundaries(program, unit.id, [&](const Value &external) {
      authorize(isNativeABI(external.at("abi")), "provider implementation requires a worker");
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
      auto &contract =
          selection.receipt.at("bindings").at(plan.bindings.at(name).adapter).at("contract");
      sites.check(source.at(unit.id), readSignature(source, unit.id), name,
                  contract.at("operations").at(name));
      if (plan.sites.size() >= 65536)
        throw Error("limit", "too many native dispatch sites");
      plan.sites.push_back({unit.id, site, name});
    });
  }
  auto &receipt = selection.receipt;
  Object rules;
  Array supplemented;
  if (approved || links.at("format") == ResourceLinks)
    rules = links.at("protocols").object();
  for (auto &[name, binding] : plan.bindings) {
    auto &operation =
        receipt.at("bindings").at(binding.adapter).at("contract").at("operations").at(name);
    auto *pin = operation.find("obligations");
    if (!pin && approved && !selection.owners.at(name).empty()) {
      // Only a pinned package may have a separate, operator-approved rule.
      // Direct native sites still need an explicit rule in the ABI contract.
      if (policy->at("operations").at(name).at("effect") == "protocol_write" &&
          binding.operation.ownership != Ownership::Borrow)
        throw Error("obligation_policy", "protocol write needs a native borrow: " + name);
      supplemented.emplace_back(name);
    } else if (bool(pin) != bool(policy) ||
               (pin && policy->at("operations").at(name) != *pin))
      throw Error("obligation_policy",
                  "native and application policies must agree for " + name);
    auto &ownership = operation.at("ownership");
    if (ownership == "value")
      continue;
    if (auto *protocol = ownership.find("protocol")) {
      const auto &pinned = protocol->at("rules");
      if (!rules.emplace(name, pinned).second && rules.at(name) != pinned)
        throw Error("resource_protocol", "cannot override pinned protocol for " + name);
    } else if (!selection.owners.at(name).empty() && rules.contains(name)) {
      throw Error("resource_protocol", "package must declare its lifecycle for " + name);
    }
    if (rules.contains(name) && rules.at(name).find("retain")) {
      auto &effects = operation.at("effects").array();
      require(std::ranges::find(effects, Value("random.read")) != effects.end(),
              "retaining a shared ticket requires random.read");
    }
  }
  if (!rules.empty() || approved || links.at("format") == ResourceLinks ||
      ((application || probe) && std::ranges::any_of(plan.bindings, [](const auto &item) {
         return item.second.operation.ownership != Ownership::Value;
       }))) {
    host::checkLifetimes(program, entry, plan, rules, service);
    receipt["format"] = ResourceResolution;
    receipt["protocols"] = std::move(rules);
  }
  if (policy) {
    receipt["format"] = "graphc.obligation-resolution/1";
    if (approved) {
      receipt["format"] = ApprovedResolution;
      receipt["policy"] = links.at("policy");
      receipt["supplemented"] = std::move(supplemented);
    }
    receipt["obligations"] = *policy;
    if (auto *limit = policy->find("deadline_ms"))
      plan.deadlineMs = limit->unsignedInteger();
    // A native transcript stores arguments and results in clear text.
    auto classified = [](const Value &boundary) {
      auto tagged = [](const Value &mark) {
        auto *tags = mark.find("labels");
        return tags && !tags->array().empty();
      };
      auto *params = boundary.find("params");
      auto *result = boundary.find("result");
      return (params && std::ranges::any_of(params->array(), tagged)) ||
             (result && tagged(*result));
    };
    auto *input = policy->find("input_labels");
    plan.classified = policy->find("classifications") || (input && !input->array().empty()) ||
                      classified(*policy);
    for (auto &[key, rule] : policy->at("operations").object()) {
      if (auto *timeout = rule.find("timeout_ms"))
        plan.timeouts[key] = timeout->unsignedInteger();
      plan.classified |= classified(rule);
    }
  }
  receipt["entry"] = entry.str();
  receipt["service"] = service;
  auto domain = approved                                         ? "obligation-resolution/2"
                : policy                                         ? "obligation-resolution/1"
                : receipt.at("format") == ResourceResolution     ? "resource-resolution/1"
                : receipt.at("format") == TypedOptionsResolution ? "native-resolution/3"
                : receipt.at("format") == ServiceResolution      ? "native-resolution/2"
                                                                 : "native-resolution/1";
  receipt["digest"] = hash(domain, encode(receipt)).hex();
  auto trust = adapterTrust(engine, receipt, adapterPolicy);
  if (probe) {
    if (service || plan.classified)
      throw Error("adapter_probe", "probes require an unclassified command");
    plan.beforePublish = [&](const auto &path, const auto &executable) {
      probe(receipt, executable, path);
    };
  }
  return {host::linkBound(program, entry, units, plan, destination, service, memoryBytes,
                          linkReceipt),
          std::move(receipt), std::move(trust)};
}
} // namespace graphc::packages
