// A malformed C return word must not be coerced to a successful Boolean.
#define GRAPHC_ENTRY invalid
#define GRAPHC_PARAMS ""
#define GRAPHC_RETURNS_BOOL 1
#include "Guard.c"

#include "Command.c"

int64_t invalid(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g,
                int64_t h) {
  return a || b || c || d || e || f || g || h ? 1 : 2;
}
