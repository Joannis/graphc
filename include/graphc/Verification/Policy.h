#pragma once
#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <set>

namespace graphc {
enum class Policy { Default, Tested, Critical, Release };
std::string_view name(Policy);
Policy policy(std::string_view name);

enum class Requirement { Type, Effects, Unit, Integration, Contract, Reproduce };
using Requirements = std::set<Requirement>;
Array describeRequirements(const Requirements &);

// A trusted launch decision, independent of graph contents and evidence.
// Both built-in names and external declarations use the same resolver.
class EvidencePolicy {
public:
  static constexpr std::string_view Format = "graphc.policy/1";
  EvidencePolicy(Policy builtin = Policy::Default);
  static EvidencePolicy parse(const Value &);
  Object value() const;
  void identify(Object &result, std::string key = "policy") const;

  const Requirements &global() const { return checks; }
  const std::map<NodeID, Requirements> &subjects() const { return selected; }
  const std::map<NodeID, Digest> &pins() const { return pinned; }
  const std::optional<Digest> &publicInterface() const { return exports; }
  const std::optional<Digest> &digest() const { return identity; }

private:
  Policy builtin;
  Requirements checks{Requirement::Type, Requirement::Effects};
  std::map<NodeID, Requirements> selected;
  std::map<NodeID, Digest> pinned;
  std::optional<Digest> exports, identity;
};
} // namespace graphc
