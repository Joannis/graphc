#pragma once

#include "graphc/Semantics/Function.h"

namespace graphc {

// A public name is a semantic commitment. Pin the declared interface even if
// callers do not exist yet, and optionally the local revisions of guarantees.
struct Export {
  NodeID target;
  Signature signature;
  std::map<NodeID, Digest> contracts{};
  // A package export may require a checked information-flow boundary.
  Value classification{};
  Object description() const;
};

struct Module {
  static constexpr std::string_view Format = "graphc.exports/1";
  static constexpr std::string_view ClassifiedFormat = "graphc.exports/2";
  static constexpr std::string_view Classification = "graphc.classification/1";
  std::map<std::string, Export, std::less<>> exports;
  std::optional<std::string> entry{};
  static bool validName(std::string_view);
  static bool reserved(const Value &payload);
  static bool accepts(const Node &);
  static void registerCheck(Engine &engine);
  static Module parse(const Value &payload);
  Value payload() const;
  std::vector<Dependency> dependencies() const;
  Node node(NodeID id, Value metadata = Object{}) const;
};

struct ExportTable {
  struct Binding {
    NodeID module, target;
  };
  std::map<std::string, Binding, std::less<>> names;
  std::optional<std::string> entry;
  Digest digest;
  NodeID resolve(std::optional<std::string_view> requested) const;
};

// Check the shape, all ABI/contract bindings and global uniqueness. This
// does not prove guarantees. The verification policy checks those separately.
ExportTable publicExports(Engine &engine);
ExportTable publicExports(const Snapshot &snapshot);
// Check a single module against a graph without putting its names in the
// application's export namespace.
void validateModule(const Snapshot &, const Node &module);
} // namespace graphc
