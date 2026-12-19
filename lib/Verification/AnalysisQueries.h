#pragma once
#include "graphc/Graph/Graph.h"

namespace graphc::detail {
struct AnalysisQuery {
  std::string_view operation;
  std::string_view query;
  bool function, contract;
};
inline constexpr AnalysisQuery Analyses[] = {
    {"graph.verify_behavior", "verify_behavior", true, false},
    {"graph.adequacy", "spec_adequacy", true, true},
    {"graph.certificate", "certificate", false, true},
    {"graph.check_certificate", "check_certificate", false, true},
    {"graph.verify_transactions", "verify_transactions", true, false},
    {"graph.verify_distributed", "verify_distributed", true, false},
    {"graph.verify_crash_consistency", "verify_crash_consistency", true, false},
    {"graph.verify_temporal", "verify_temporal", true, false},
    {"graph.validate_translation", "validate_translation", true, false},
    {"graph.discover_invariants", "discover_invariants", true, true},
};
inline std::string_view analysisQuery(std::string_view operation) {
  for (auto entry : Analyses)
    if (entry.operation == operation)
      return entry.query;
  return {};
}
inline bool supportsAnalysis(std::string_view query, NodeKind kind) {
  for (auto entry : Analyses)
    if (query == entry.query)
      return (kind == NodeKind::Function && entry.function) ||
             (kind == NodeKind::Contract && entry.contract);
  return false;
}
inline Value analysisParameters(const Value &args) {
  auto *request = args.find("request");
  return request && !request->object().empty() ? *request : Value{};
}
} // namespace graphc::detail
