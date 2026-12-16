// Standalone failure handler for GraphC's public C ABI.
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

_Noreturn void graphc_fail(int64_t code, uint64_t high, uint64_t low, uint64_t site) {
  const char *reason = code == 1   ? "division"
                       : code == 2 ? "assertion"
                       : code == 3 ? "depth"
                       : code == 4 ? "bounds"
                       : code == 5 ? "variant"
                       : code == 6 ? "byte_range"
                       : code == 7 ? "output_limit"
                                   : "guard";
  fprintf(stderr,
          "{\"error\":\"%s\",\"node\":\"%08" PRIx64 "-%04" PRIx64 "-%04" PRIx64 "-%04" PRIx64
          "-%012" PRIx64 "\",\"site\":%" PRIu64 "}\n",
          reason, high >> 32, (high >> 16) & UINT64_C(0xffff), high & UINT64_C(0xffff),
          low >> 48, low & UINT64_C(0xffffffffffff), site);
  exit(2);
}
