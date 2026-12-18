// Standalone failure handler for GraphC's public C ABI.
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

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
  fprintf(stderr,
          "{\"error\":\"%s\",\"node\":\"%08" PRIx64 "-%04" PRIx64 "-%04" PRIx64 "-%04" PRIx64
          "-%012" PRIx64 "\",\"site\":%" PRIu64 "}\n",
          reason, high >> 32, (high >> 16) & UINT64_C(0xffff), high & UINT64_C(0xffff),
          low >> 48, low & UINT64_C(0xffffffffffff), site);
  exit(2);
}
