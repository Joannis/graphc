#pragma once
// DO NOT MERGE. Observes the existing optional solver calls without changing
// the result, solver limits, allowance, or any pruning/proof decision.
#include <z3++.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace graphc::detail::diagnostic {
class PruneRepeat {
  using Clock = std::chrono::steady_clock;
  struct Seen {
    z3::expr formula; // Pin AST ID while the observer exists.
    bool sat = false, unsat = false;
  };
  const char *path = std::getenv("GRAPHC_SYNTHETIC_REPEAT_METRICS");
  bool object;
  std::unordered_map<unsigned, Seen> seen;
  uint64_t checks = 0, observed = 0, duplicate = 0, antecedentSat = 0, antecedentUnsat = 0,
           unknown = 0, timeout = 0, timeoutAfterSat = 0, timeoutAfterUnsat = 0,
           conflict = 0, skipped = 0, observerNs = 0, solverNs = 0;
  bool limited = false;

public:
  explicit PruneRepeat(bool object) : object(object) {}
  void record(const z3::expr &formula, z3::check_result status, bool timedOut,
              uint64_t solveNs) noexcept {
    if (!path || !*path) return;
    ++checks;
    solverNs += solveNs;
    unknown += status == z3::unknown;
    timeout += timedOut;
    // Stop observing this stage after 1ms of cumulative measurement work.
    // The existing solver and proof continue untouched after a limit.
    if (limited || checks > 256) { ++skipped; return; }
    auto began = Clock::now();
    try {
      auto id = formula.id();
      auto it = seen.find(id);
      if (it != seen.end()) {
        if (!z3::eq(it->second.formula, formula)) {
          // Never infer an equality from a hash or AST ID alone.
          ++skipped;
        } else {
          ++observed;
          ++duplicate;
          auto &entry = it->second;
          antecedentSat += entry.sat;
          antecedentUnsat += entry.unsat;
          timeoutAfterSat += timedOut && entry.sat;
          timeoutAfterUnsat += timedOut && entry.unsat;
          conflict += (status == z3::sat && entry.unsat) ||
                      (status == z3::unsat && entry.sat);
          entry.sat |= status == z3::sat;
          entry.unsat |= status == z3::unsat;
        }
      } else {
        seen.emplace(id, Seen{formula, status == z3::sat, status == z3::unsat});
        ++observed;
      }
    } catch (...) {
      ++skipped;
      limited = true;
    }
    observerNs += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-began).count();
    if (observerNs > 1000000) limited = true;
  }
  ~PruneRepeat() noexcept {
    if (!path || !*path || !checks) return;
    try {
      // Bounded rows; no output expression, symbol, model, ID or query dump.
      // Only this public fixture workflow supplies the path.
      static std::atomic<unsigned> rows{0};
      if (rows.fetch_add(1, std::memory_order_relaxed) >= 1024) return;
      std::ostringstream line;
      line << (object ? "object" : "llvm_ir") << " checks=" << checks
           << " observed=" << observed << " duplicate=" << duplicate
           << " antecedent_sat=" << antecedentSat << " antecedent_unsat=" << antecedentUnsat
           << " unknown=" << unknown << " timeout=" << timeout
           << " timeout_after_sat=" << timeoutAfterSat << " timeout_after_unsat=" << timeoutAfterUnsat
           << " conflict=" << conflict << " skipped=" << skipped << " limited=" << limited
           << " observer_ns=" << observerNs << " solver_ns=" << solverNs << '\n';
      std::ofstream out(path, std::ios::app);
      out << line.str();
    } catch (...) {
      // A diagnostic error cannot affect verification or publish evidence.
    }
  }
};
} // namespace graphc::detail::diagnostic
