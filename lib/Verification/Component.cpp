#include "graphc/Verification/Component.h"
#include "../Semantics/Layouts.h"
#include "Component.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Library.h"
#include "graphc/Verification/Verification.h"
#include <set>

namespace graphc {
namespace {
std::vector<NodeID> members(const Snapshot &source, NodeID module) {
  const auto &root = source.at(module);
  if (!Module::accepts(root))
    throw Error("component", "expected an export module", module.str());
  auto api = Module::parse(root.payload);
  if (api.dependencies() != root.dependencies)
    throw Error("component", "inconsistent export edges", module.str());

  auto selected = detail::componentMembers(source, api, [](NodeID) { return true; });
  selected.insert(module);
  return {selected.begin(), selected.end()};
}
} // namespace

std::set<NodeID> detail::componentMembers(const Snapshot &source, const Module &api,
                                          const std::function<bool(NodeID)> &local) {
  std::set<NodeID> selected;
  std::vector<NodeID> functions;
  std::vector<NodeID> contracts;
  std::set<NodeID> constants, layouts, fixtures;
  auto visit = [&](NodeID id) {
    if (!local(id))
      return;
    if (source.at(id).kind != NodeKind::Function)
      throw Error("component", "expected a function", id.str());
    if (selected.insert(id).second)
      functions.push_back(id);
  };
  auto resolve = [&](NodeID id) {
    return detail::resolveLayout(id, [&](NodeID ref) {
      selected.insert(ref);
      layouts.insert(ref);
      return detail::semanticRead(source.at(ref));
    });
  };
  for (const auto &[label, descriptor] : api.exports)
    visit(descriptor.target);
  // Only walk forward along function calls. A library obligation can
  // have unrelated downstream consumers, including callers' contracts.
  for (size_t i = 0; i < functions.size(); ++i) {
    auto id = functions[i];
    for (auto edge : source.at(id).dependencies) {
      if (edge.kind == DependencyKind::Layout) {
        if (!layouts.contains(edge.target))
          (void)resolve(edge.target);
        continue;
      }
      if (edge.kind == DependencyKind::Resource) {
        if (constants.insert(edge.target).second) {
          const auto &data = source.at(edge.target);
          try {
            (void)Constant::read(detail::semanticRead(data), resolve);
          } catch (const Error &e) {
            throw e.atNode(edge.target.str());
          }
          selected.insert(edge.target);
        }
        continue;
      }
      if (edge.kind != DependencyKind::Implementation)
        throw Error("component", "invalid function dependency", id.str());
      visit(edge.target);
    }
    for (auto incoming : source.incoming(id)) {
      if (incoming.kind != DependencyKind::Implementation || !local(incoming.target))
        continue;
      auto kind = source.at(incoming.target).kind;
      const auto &binding = source.at(incoming.target);
      if (library::is(binding, library::Optimization)) {
        selected.insert(binding.id);
        visit(NodeID::parse(binding.payload.at("source").string()));
        visit(NodeID::parse(binding.payload.at("chosen").string()));
      }
      if (library::is(binding, library::Derivative)) {
        selected.insert(binding.id);
        visit(NodeID::parse(binding.payload.at("source").string()));
      }
      if (library::is(binding, library::Specialization)) {
        selected.insert(binding.id);
        selected.insert(NodeID::parse(binding.payload.at("template").string()));
      }
      if (library::isResolution(binding) || library::is(binding, library::Generic))
        selected.insert(binding.id);
      if (library::is(binding, library::Implementation)) {
        selected.insert(binding.id);
        for (auto link : binding.dependencies)
          if (local(link.target) && library::reserved(source.at(link.target).payload))
            selected.insert(link.target);
      }
      if (kind == NodeKind::Test && selected.insert(incoming.target).second) {
        const auto &test = source.at(incoming.target);
        if (test.dependencies != testNode(test.id, test.payload).dependencies)
          throw Error("component", "inconsistent test edges", test.id.str());
        for (auto edge : test.dependencies) {
          if (edge.kind != DependencyKind::Resource)
            continue;
          if (!fixtures.insert(edge.target).second)
            continue;
          auto ids = fixtureParts(source.at(edge.target));
          selected.insert(edge.target);
          selected.insert(ids.begin(), ids.end());
        }
      }
      if (kind == NodeKind::Contract) {
        if (selected.insert(incoming.target).second)
          contracts.push_back(incoming.target);
        if (auto *derivation = binding.payload.find("instance")) {
          auto family = NodeID::parse(derivation->at("generic").string());
          if (local(family)) {
            selected.insert(family);
            visit(NodeID::parse(source.at(family).payload.at("subject").string()));
          }
        }
      }
    }
  }
  // A local projection can describe an imported public subject. It belongs
  // to the consumer through a contract edge even though its subject does
  // not belong to this package. Follow only the declared premises.
  for (size_t i = 0; i < contracts.size(); ++i) {
    auto id = contracts[i];
    for (auto back : source.incoming(id))
      if (local(back.target) && source.at(back.target).kind == NodeKind::Proof)
        selected.insert(back.target);
    for (auto edge : source.at(id).dependencies) {
      if (edge.kind != DependencyKind::Contract || !local(edge.target))
        continue;
      auto &sourceLaw = source.at(edge.target);
      if (sourceLaw.kind == NodeKind::Contract && sourceLaw.payload.find("projection") &&
          selected.insert(edge.target).second)
        contracts.push_back(edge.target);
    }
  }
  return selected;
}

Snapshot moduleSnapshot(const Snapshot &source, NodeID module) {
  // A projection omits the original lock, so check the source before
  // copying any installed bindings into a standalone component.
  (void)packages::installed(source);
  auto ids = members(source, module);
  return source.subset(ids);
}

NodeID componentRoot(const Snapshot &component) {
  auto modules = component.select({NodeKind::Module});
  if (modules.size() != 1)
    throw Error("component", "composition requires exactly one export module");
  auto id = modules.front();
  if (members(component, id).size() != component.size())
    throw Error("component", "archive contains unrelated nodes", id.str());
  return id;
}
} // namespace graphc
