#pragma once

#include "Plan.h"

namespace graphc::library {

inline constexpr std::string_view SelectedResult = "graphc.resolution/4";
inline constexpr std::string_view CheckedFlow = "graphc.resolution/5";

inline constexpr std::string_view Hierarchy = "graphc.resolution/6";
bool usesSubplans(const Value &request);

inline bool resolutionFormat(std::string_view tag) {
  return tag == Resolution || tag == Dataflow || tag == Bounded || tag == SelectedResult ||
         tag == CheckedFlow || tag == Hierarchy;
}

// A schedule binds each result once. References to preceding steps are
// lexical local depths only after the schedule has been checked.
struct Flow {
  explicit Flow(const Value &request);
  Array argumentTypes(const Value &step) const;
  bool accepts(const Value &step, const Signature &callee) const;
  void append(const Value &step, NodeID subject, const Signature &callee);
  Node finish(NodeID entry, const Value &request) &&;

  Signature signature;
  size_t resultStep;
  Array links;

private:
  struct Source {
    Type type;
    Value expression;
  };
  Source source(const Value &, size_t depth) const;
  Source source(const Value &ref) const { return source(ref, results.size()); }
  std::vector<Type> results;
  Array calls;
  bool recovering;
};

std::set<size_t> consumedResults(const Value &request, size_t selected);
void expandRecovery(Object &request);
Value recoveryBody(const Value &request, const Type &output, Array calls,
                   std::span<const Type> results, size_t selected);
Object checkRecovery(Engine &, NodeID, const Value &request, Array &outstanding);
Value recoveryPolicy(std::span<const Match>, const Value &policy);
Array normalizeSteps(const Value &request);
Value stepRequirements(const Value &request, size_t index, const Entry &);
bool flowRequiresProof(const Value &request, std::span<const Match> calls);
Node dataflow(const Snapshot &, NodeID entry, std::span<const NodeID> subjects,
              const Value &request);
} // namespace graphc::library
