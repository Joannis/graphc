#pragma once
#include "graphc/API/Session.h"

namespace graphc::release {
inline constexpr std::string_view Format = "graphc.release-plan/1";

struct Plan {
  Value manifest;
  Runner::ObjectPins objects;
  Digest review() const;
  Object describe(const Engine &, bool verbose) const;
};

// Reconstruct from the selected snapshot, using only the operator's policy.
// The caller registers verification with this engine before planning.
Plan plan(Engine &, const SessionOptions &, NodeID);
} // namespace graphc::release
