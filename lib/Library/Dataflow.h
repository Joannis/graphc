#pragma once

#include "Plan.h"

namespace graphc::library {

inline constexpr std::string_view SelectedResult = "graphc.resolution/4";

inline bool resolutionFormat(std::string_view tag) {
  return tag == Resolution || tag == Dataflow || tag == Bounded || tag == SelectedResult;
}

// A schedule binds each result once. References to preceding steps are
// lexical local depths only after the schedule has been checked.
struct Flow {
  explicit Flow(const Value &request);
  Array argumentTypes(const Value &step) const;
  bool accepts(const Value &step, const Signature &callee) const;
  void append(const Value &step, NodeID subject, const Signature &callee);
  Node finish(NodeID entry) &&;

  Signature signature;
  size_t resultStep;
  Array links;

private:
  struct Source {
    Type type;
    Value expression;
  };
  Source source(const Value &) const;
  std::vector<Type> results;
  Array calls;
};

Array normalizeSteps(const Value &request);
Value stepRequirements(const Value &request, size_t index, const Entry &);
bool flowRequiresProof(const Value &request, std::span<const Match> calls);
Node dataflow(const Snapshot &, NodeID entry, std::span<const NodeID> subjects,
              const Value &request);
} // namespace graphc::library
