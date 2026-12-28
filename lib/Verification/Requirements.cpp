#include "graphc/Verification/Policy.h"
#include <algorithm>
#include <array>

namespace graphc {
namespace {
using enum Requirement;
constexpr std::array<std::string_view, 6> names{
    "type_checked",       "effects_checked",
    "unit_tests_passed",  "integration_tests_passed",
    "contracts_verified", "reproducible_artifact"};

Requirements parseChecks(const Value &value, bool subject) {
  Requirements checks;
  for (const auto &field : value.array()) {
    auto entry = std::ranges::find(names, field.string());
    if (entry == names.end())
      throw Error("policy", "unknown evidence requirement");
    auto check = static_cast<Requirement>(entry - names.begin());
    if (subject && check != Unit && check != Contract && check != Integration)
      throw Error("policy", "expected unit, integration or contract coverage on a function");
    if (!checks.insert(check).second)
      throw Error("policy", "duplicate evidence requirement");
  }
  if (subject && checks.empty())
    throw Error("policy", "expected a nonempty subject requirement");
  return checks;
}
} // namespace

Array describeRequirements(const Requirements &checks) {
  Array result;
  for (auto check : checks)
    result.emplace_back(names.at(static_cast<size_t>(check)));
  return result;
}

EvidencePolicy::EvidencePolicy(Policy base) : builtin(base) {
  switch (base) {
  case Policy::Default:
    break;
  case Policy::Tested:
    checks.insert(Unit);
    break;
  case Policy::Critical:
    checks.insert(Contract);
    break;
  case Policy::Release:
    checks.insert({Integration, Reproduce});
    break;
  default:
    throw Error("policy", "unknown policy");
  }
}

EvidencePolicy EvidencePolicy::parse(const Value &document) {
  auto format = document.at("format").string();
  if (format != Format && format != AnalysisFormat && format != BudgetFormat)
    throw Error("policy", "unsupported policy format");
  for (const auto &[field, ignored] : document.object())
    if (field != "format" && field != "require" && field != "subjects" && field != "pins" &&
        field != "public_interface" && !(format != Format && field == "analyses") &&
        !(format == BudgetFormat && field == "budgets"))
      throw Error("policy", "unknown policy field");
  EvidencePolicy result;
  auto coverage = parseChecks(document.at("require"), false);
  result.checks.insert(coverage.begin(), coverage.end());
  if (auto *subjects = document.find("subjects"))
    for (const auto &[id, checks] : subjects->object())
      result.selected.emplace(NodeID::parse(id), parseChecks(checks, true));
  if (auto *pins = document.find("pins"))
    for (const auto &[id, revision] : pins->object())
      result.pinned.emplace(NodeID::parse(id), Digest::parse(revision.string()));
  if (auto *api = document.find("public_interface"))
    result.exports = Digest::parse(api->string());
  if (format == AnalysisFormat || document.find("analyses")) {
    const auto &list = document.at("analyses").array();
    if (list.empty() || list.size() > 32)
      throw Error("policy", "expected 1..32 required analyses");
    std::map<std::string, AnalysisRule> sorted;
    for (auto &item : list) {
      auto rule = AnalysisRule::parse(item);
      auto key = encode(rule.value());
      if (!sorted.emplace(key, std::move(rule)).second)
        throw Error("policy", "duplicate analysis requirement");
    }
    for (auto &[key, rule] : sorted)
      result.rules.push_back(std::move(rule));
  }
  if (format == BudgetFormat) {
    const auto &list = document.at("budgets").array();
    if (list.empty() || list.size() > 8)
      throw Error("policy", "expected 1..8 engineering budgets");
    std::map<Digest, EngineeringBudget> sorted;
    for (const auto &item : list) {
      auto rule = EngineeringBudget::parse(item);
      if (!sorted.emplace(rule.digest(), std::move(rule)).second)
        throw Error("policy", "duplicate engineering budget");
    }
    for (auto &[key, rule] : sorted)
      result.engineering.push_back(std::move(rule));
  }
  result.identity = hash("policy", encode(result.value()));
  return result;
}

Object EvidencePolicy::value() const {
  Object subjects, pins;
  for (const auto &[id, requirements] : selected)
    subjects[id.str()] = describeRequirements(requirements);
  for (const auto &[id, digest] : pinned)
    pins[id.str()] = digest.hex();
  Object result{{"format", format()},
                {"require", describeRequirements(checks)},
                {"subjects", std::move(subjects)},
                {"pins", std::move(pins)}};
  if (!rules.empty()) {
    Array entries;
    for (auto &rule : rules)
      entries.emplace_back(rule.value());
    result["analyses"] = std::move(entries);
  }
  if (!engineering.empty()) {
    Array entries;
    for (const auto &rule : engineering)
      entries.emplace_back(rule.value());
    result["budgets"] = std::move(entries);
  }
  if (exports)
    result["public_interface"] = exports->hex();
  return result;
}

void EvidencePolicy::identify(Object &result, std::string key) const {
  result[std::move(key)] = identity ? "custom" : name(builtin);
  if (identity)
    result["policy_digest"] = identity->hex();
}
} // namespace graphc
