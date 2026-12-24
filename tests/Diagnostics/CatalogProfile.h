#pragma once
// DO NOT MERGE. This opt-in diagnostic records bounded numeric phase metrics
// from the public built-in catalog only. It does not inspect graph contents.
#include "graphc/Graph/Value.h"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <string_view>
#include <sys/resource.h>

namespace graphc::api::standard::diagnostic {
inline void catalogEvent(size_t release, bool uncached, std::string_view phase,
                         std::string_view event, const Value *report = nullptr) noexcept {
  const char *path = std::getenv("GRAPHC_SYNTHETIC_CATALOG_METRICS");
  if (!path || !*path || release > 44) return;
  try {
    // At most eight phase records per release, plus process markers, per build.
    static unsigned records = 0;
    if (++records > 360) return;
    struct rusage self{}, children{};
    if (getrusage(RUSAGE_SELF, &self) || getrusage(RUSAGE_CHILDREN, &children)) return;
    auto us = [](const timeval &t) { return 1000000LL * t.tv_sec + t.tv_usec; };
    auto now = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::ofstream out(path, std::ios::app);
    out << "phase " << (uncached ? "uncached" : "cached") << ' ' << release << ' '
        << phase << ' ' << event << " wall_us=" << now
        << " self_user_us=" << us(self.ru_utime) << " self_sys_us=" << us(self.ru_stime)
        << " children_user_us=" << us(children.ru_utime) << " children_sys_us=" << us(children.ru_stime)
        << " self_hwm_kib=" << self.ru_maxrss << " children_hwm_kib=" << children.ru_maxrss;
    if (report) {
      if (auto *stats = report->find("stats")) {
        for (auto key : {"solver_checks", "compilation_executions", "test_executions",
                         "test_cases", "verification_executions", "query_executions",
                         "query_reused", "cache_validations", "memory_hits", "jit_links"}) {
          if (auto *value = stats->find(key)) out << ' ' << key << '=' << value->unsignedInteger();
        }
      }
    }
    out << '\n';
  } catch (...) {
    // Never change a proof result or gate when the diagnostic is unavailable.
  }
}
} // namespace graphc::api::standard::diagnostic
