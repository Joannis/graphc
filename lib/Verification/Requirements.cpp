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
  if (document.at("format").string() != Format)
    throw Error("policy", "unsupported policy format");
  for (const auto &[field, ignored] : document.object())
    if (field != "format" && field != "require" && field != "subjects" && field != "pins" &&
        field != "public_interface")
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
  result.identity = hash("policy", encode(result.value()));
  return result;
}

Object EvidencePolicy::value() const {
  Object subjects, pins;
  for (const auto &[id, requirements] : selected)
    subjects[id.str()] = describeRequirements(requirements);
  for (const auto &[id, digest] : pinned)
    pins[id.str()] = digest.hex();
  Object result{{"format", Format},
                {"require", describeRequirements(checks)},
                {"subjects", std::move(subjects)},
                {"pins", std::move(pins)}};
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
