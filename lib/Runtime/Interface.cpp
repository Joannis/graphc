#include "../Semantics/TypeReferences.h"
#include "graphc/Bindings/Bindings.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Runtime/Library.h"
#include "graphc/Semantics/Module.h"
#include <algorithm>
#include <set>

namespace graphc {
namespace {
using Kind = Type::Kind;

struct Types {
  const Snapshot &snapshot;
  std::map<std::string, Value> layouts;
  std::map<std::string, std::set<std::string>> names;
  std::set<NodeID> seen;

  void add(const Type &t) {
    if (t.scalar() || !layouts.try_emplace(cType(t), t.value()).second)
      return;
    if (t.borrowed())
      add(t.storage());
    if (t.collection() && !t.storage().boxed())
      return add(t.element());
    if (t.kind() != Kind::Enum && t.kind() != Kind::String)
      for (size_t i = 0; i < t.length(); ++i)
        add(t.part(i));
  }

  // Names are display metadata. They label a structural layout for a reader
  // and take no part in type identity.
  void name(const Value &ref) {
    auto id = NodeID::parse(ref.string());
    if (!seen.insert(id).second)
      return;
    const auto &node = snapshot.at(id);
    if (const auto *label = node.metadata.find("name"))
      if (const auto *text = std::get_if<std::string>(&label->data))
        names[cType(readLayout(snapshot, id))].insert(*text);
    detail::eachTypeReference(node.payload.at("layout"), [&](auto &child) { name(child); });
  }
};
} // namespace

Object bindingInterface(const Snapshot &snapshot, const ExportTable &exports,
                        std::span<const CompiledUnit> units, const Target &target) {
  Types types{snapshot, {}, {}, {}};
  for (const auto &[label, binding] : exports.names) {
    if (std::ranges::find(units, binding.target, &CompiledUnit::id) == units.end())
      continue;
    auto signature = readSignature(snapshot, binding.target);
    for (const auto &param : signature.parameters)
      types.add(param);
    types.add(signature.result);
    detail::eachInterfaceReference(snapshot.at(binding.target).payload.at("interface"),
                                   [&](auto &ref) { types.name(ref); });
  }
  Object layouts;
  for (auto &[key, layout] : types.layouts) {
    const auto &names = types.names[key];
    layouts[key] =
        Object{{"layout", std::move(layout)}, {"names", Array(names.begin(), names.end())}};
  }
  // The frame ABI is not part of the public interface digest. A wrapper must
  // not link against objects that decode its frames differently.
  auto pin = "graphc_interface_" +
             std::to_string(target.identity().at("abi").unsignedInteger()) + "_" +
             exports.digest.hex();
  return {{"format", bindings::Format},
          {"pin", std::move(pin)},
          {"targets", Target::triples()},
          {"types", std::move(layouts)}};
}

std::string interfacePin(const Target &target, const std::string &name) {
  return emitObject("target datalayout = \"" + target.layout + "\"\ntarget triple = \"" +
                        target.triple + "\"\n@" + name + " = constant i8 1\n",
                    NodeID{}, target);
}
} // namespace graphc
