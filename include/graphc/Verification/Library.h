#pragma once

#include "graphc/Verification/Verification.h"

namespace graphc::library {
// Reserved graph records. Each has an independent UUID, revision and edges.
// Evidence contains references to ordinary obligations, never a verdict.
inline constexpr std::string_view Capability = "graphc.capability/1";
inline constexpr std::string_view Specification = "graphc.specification/1";
inline constexpr std::string_view Implementation = "graphc.implementation/1";
inline constexpr std::string_view Applicability = "graphc.applicability/1";
inline constexpr std::string_view Evidence = "graphc.evidence/1";
inline constexpr std::string_view Resolution = "graphc.resolution/1";
inline constexpr std::string_view Dataflow = "graphc.resolution/2";
inline constexpr std::string_view Bounded = "graphc.resolution/3";
inline constexpr std::string_view Generic = "graphc.generic/1";
inline constexpr std::string_view Optimization = "graphc.optimization/1";
inline constexpr std::string_view Tuning = "graphc.optimization/2";
inline constexpr std::string_view Derivative = "graphc.derivative/1";
inline constexpr std::string_view Template = "graphc.template/1";
inline constexpr std::string_view Specialization = "graphc.specialization/1";
inline constexpr std::string_view Instance = "graphc.instance/1";

// An order- or copy-parametric family is backed by an ordinary verified
// representative, with a checked fragment for transporting its theorem.
Node generic(const Node &implementation, NodeID contract, const Value &declaration);

bool reserved(const Value &payload);
bool is(const Node &, std::string_view format);
inline bool isOptimization(const Node &node) {
  return is(node, Optimization) || is(node, Tuning);
}
bool isResolution(const Node &);
Node record(NodeID, const Value &payload, Value metadata = Object{});
// A local challenge remembers a question, never a trusted verdict.
inline constexpr size_t MaxRetainedChallenges = 8;
Node retainedChallenge(NodeID subject, const Value &law);
void validate(const Snapshot &);
void registerQueries(Engine &, const Target &, SolverOptions);
Node pipeline(const Snapshot &, NodeID entry, std::span<const NodeID> subjects);
Digest policyKey(const EvidencePolicy &);
Array targetObjects(Engine &, NodeID);
Array checkResolutions(Engine &, const EvidencePolicy &, std::optional<NodeID> root = {},
                       bool live = false, std::optional<uint64_t> runtimeMemory = {},
                       std::optional<std::string_view> outputTarget = {});

// Generate the five bindings for an already typed declaration. Only
// contract nodes with matching subjects and formulas can back a guarantee.
std::vector<Node> bindings(NodeID subject, const Signature &, const Value &description,
                           std::span<const NodeID> tests, const Node *contract);
} // namespace graphc::library
