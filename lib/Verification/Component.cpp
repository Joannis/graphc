#include "graphc/Verification/Component.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Semantics/Module.h"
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

  std::set<NodeID> selected{module};
  std::vector<NodeID> functions;
  std::set<NodeID> constants, layouts, fixtures;
  auto visit = [&](NodeID id) {
    if (source.at(id).kind != NodeKind::Function)
      throw Error("component", "expected a function", id.str());
    if (selected.insert(id).second)
      functions.push_back(id);
  };
  for (const auto &[label, descriptor] : api.exports)
    visit(descriptor.target);
  // Only walk forward along function calls. A library obligation can
  // have unrelated downstream consumers, including callers' contracts.
  for (size_t i = 0; i < functions.size(); ++i) {
    auto id = functions[i];
    for (auto edge : source.at(id).dependencies) {
      if (edge.kind == DependencyKind::Layout) {
        if (layouts.insert(edge.target).second) {
          selected.insert(edge.target);
          const auto &data = source.at(edge.target);
          try {
            (void)TypeDefinition::read(
                {data.kind, data.payload, data.dependencies, data.revision});
          } catch (const Error &e) {
            throw e.atNode(edge.target.str());
          }
        }
        continue;
      }
      if (edge.kind == DependencyKind::Resource) {
        if (constants.insert(edge.target).second) {
          const auto &data = source.at(edge.target);
          try {
            (void)Constant::read({data.kind, data.payload, data.dependencies, data.revision});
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
      if (incoming.kind != DependencyKind::Implementation)
        continue;
      auto kind = source.at(incoming.target).kind;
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
        selected.insert(incoming.target);
        for (auto back : source.incoming(incoming.target))
          if (source.at(back.target).kind == NodeKind::Proof)
            selected.insert(back.target);
      }
    }
  }
  return {selected.begin(), selected.end()};
}
} // namespace

Snapshot moduleSnapshot(const Snapshot &source, NodeID module) {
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
