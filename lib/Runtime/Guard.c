// Standalone failure handler for GraphC's public C ABI.
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

// A buffered write can succeed before the descriptor rejects the data.
static inline int gc_flush(FILE *stream) { return !fflush(stream) && !ferror(stream); }

// Diagnostics accompany an existing failure. Preserve its nonzero status
// even if stderr is broken. Never try to report stderr failure to itself.
#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static inline int gc_report(int status, const char *format, ...) {
  va_list args;
  va_start(args, format);
  int written = vfprintf(stderr, format, args);
  va_end(args);
  if (written < 0 || !gc_flush(stderr))
    return status ? status : 3;
  return status;
}

#ifdef GRAPHC_ENTRY
#include <signal.h>
// In a standalone process a broken output pipe must reach the write check
// and run normal exit handlers, including native resource cleanup.
static inline int gc_output_setup(void) {
#ifdef SIGPIPE
  if (signal(SIGPIPE, SIG_IGN) == SIG_ERR)
    return gc_report(3, "{\"error\":\"signal\"}\n");
#endif
  return 0;
}

static inline int gc_output_error(void) { return gc_report(3, "{\"error\":\"output\"}\n"); }
#endif

_Noreturn void graphc_fail(int64_t code, uint64_t high, uint64_t low, uint64_t site) {
#ifdef GRAPHC_TASK_RUNTIME_H
  if (gc_task_child())
    gc_task_guard(code, high, low, site);
#endif
  // Keep the standalone source in sync with graphc/Lowering/GuardCodes.h.
  static const char *const reasons[] = {
      "guard",   "division",   "assertion",     "depth",       "bounds",
      "variant", "byte_range", "output_limit",  "capacity",    "unicode",
      "numeric", "allocation", "invalid_owner", "missing_key", "capability_limit"};
  const char *reason =
      (uint64_t)code < sizeof reasons / sizeof reasons[0] ? reasons[code] : reasons[0];
  exit(gc_report(2,
                 "{\"error\":\"%s\",\"node\":\"%08" PRIx64 "-%04" PRIx64 "-%04" PRIx64
                 "-%04" PRIx64 "-%012" PRIx64 "\",\"site\":%" PRIu64 "}\n",
                 reason, high >> 32, (high >> 16) & UINT64_C(0xffff), high & UINT64_C(0xffff),
                 low >> 48, low & UINT64_C(0xffffffffffff), site));
}
