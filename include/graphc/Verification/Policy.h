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

// An operator-supplied analysis on a specific function or contract.
// Reference pins identify the closed model functions independently of
// the implementation being checked.
struct AnalysisRule {
  NodeID id;
  std::string operation;
  Value request;
  std::map<std::string, Digest, std::less<>> references;
  static AnalysisRule parse(const Value &);
  Object value() const;
  bool contract() const;
};

// Operator-owned per-function engineering requirements. Parsing validates the
// complete document. Rules and empirical receipts have separate identities.
struct EngineeringBudget {
  static constexpr std::string_view Format = "graphc.engineering-budget/1";
  NodeID id;
  Value document;
  static EngineeringBudget parse(const Value &);
  Value value() const { return document; }
  Digest digest() const;
  bool required() const { return document.at("mode") == "required"; }
};

// A trusted launch decision, independent of graph contents and evidence.
// Both built-in names and external declarations use the same resolver.
class EvidencePolicy {
public:
  static constexpr std::string_view Format = "graphc.policy/1";
  static constexpr std::string_view AnalysisFormat = "graphc.policy/2";
  static constexpr std::string_view BudgetFormat = "graphc.policy/3";
  std::string_view format() const {
    if (!engineering.empty())
      return BudgetFormat;
    return analyses().empty() ? Format : AnalysisFormat;
  }
  EvidencePolicy(Policy builtin = Policy::Default);
  static EvidencePolicy parse(const Value &);
  Object value() const;
  void identify(Object &result, std::string key = "policy") const;

  const std::vector<EngineeringBudget> &budgets() const { return engineering; }
  const std::vector<AnalysisRule> &analyses() const { return rules; }
  std::set<NodeID> analysisRoots() const;
  bool requiresTranslation(std::string_view stage = {}) const;
  bool requiresObjectValidation() const;
  const Requirements &global() const { return checks; }
  const std::map<NodeID, Requirements> &subjects() const { return selected; }
  const std::map<NodeID, Digest> &pins() const { return pinned; }
  const std::optional<Digest> &publicInterface() const { return exports; }
  const std::optional<Digest> &digest() const { return identity; }

private:
  Policy builtin;
  Requirements checks{Requirement::Type, Requirement::Effects};
  std::vector<AnalysisRule> rules;
  std::vector<EngineeringBudget> engineering;
  std::map<NodeID, Requirements> selected;
  std::map<NodeID, Digest> pinned;
  std::optional<Digest> exports, identity;
};
} // namespace graphc
