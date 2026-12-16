#include "graphc/Verification/Verification.h"
#include <algorithm>
#include <array>

namespace graphc {
namespace {
constexpr std::array<std::string_view, 9> StatusNames{
    "not_evaluated", "passed",  "failed",      "proven", "disproven",
    "unknown",       "timeout", "unsupported", "stale"};

} // namespace

Status parseStatus(std::string_view s) {
  auto pos = std::find(StatusNames.begin(), StatusNames.end(), s);
  if (pos == StatusNames.end())
    throw Error("evidence", "unrecognized verification result");
  return static_cast<Status>(pos - StatusNames.begin());
}

std::string_view name(Status status) { return StatusNames.at(static_cast<size_t>(status)); }

Value diagnostic(const Error &e) {
  Object fields{{"error", e.code}, {"message", e.what()}, {"node", e.node}};
  if (e.location)
    fields["location"] = Object{{"field", e.location->field},
                                {"path", e.location->path},
                                {"operation", e.location->operation}};
  if (auto *failure = dynamic_cast<const GuardFailure *>(&e))
    fields.emplace("case", failure->index);
  return fields;
}

} // namespace graphc
