#pragma once
// DO NOT MERGE. Disabled in normal builds; capture ONLY synthetic fixtures
// in a private temporary directory set by the dedicated diagnostic CI step.
#include <z3++.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace graphc::detail::diagnostic {
inline void capturePrune(z3::solver &solver, bool object, unsigned timeout, unsigned rlimit) {
  const char *path = std::getenv("GRAPHC_SYNTHETIC_PRUNE_DIR");
  if (!path || !*path) return;
  try {
    // Bound the expression before asking Z3 to serialize it. At most eight
    // captures per fixture and 256KiB per capture; no logs or upload.
    auto assertions = solver.assertions();
    if (assertions.size() != 1) return;
    std::unordered_set<unsigned> seen;
    std::vector<z3::expr> pending{assertions[0]};
    unsigned edges = 0;
    while (!pending.empty()) {
      auto e = pending.back();
      pending.pop_back();
      if (!seen.insert(e.id()).second) continue;
      if (seen.size() > 4096 || !e.is_app()) return;
      for (unsigned i = 0; i < e.num_args(); ++i) {
        if (++edges > 8192) return;
        pending.push_back(e.arg(i));
      }
    }
    auto query = solver.to_smt2();
    if (query.size() > 256 * 1024) return;
    for (unsigned i = 0; i < 8; ++i) {
      auto slot = std::filesystem::path(path) / std::to_string(i);
      if (!std::filesystem::create_directory(slot)) continue;
      std::ofstream meta(slot / "limits.txt");
      meta << (object ? "object" : "llvm_ir") << ' ' << timeout << ' ' << rlimit << '\n';
      std::ofstream out(slot / "query.smt2");
      out << query;
      return;
    }
  } catch (...) {
    // Diagnostic failure must not change solver result or proof gates.
  }
}
} // namespace graphc::detail::diagnostic
