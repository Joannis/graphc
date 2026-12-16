#include <stdint.h>
#include <stdlib.h>

// Link only. Generated code is executed by graph-runner in the runtime tests.
extern int64_t GRAPH_ENTRY(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                           int64_t);

_Noreturn void graphc_fail(int64_t reason, int64_t uuidHigh, int64_t uuidLow) {
  (void)reason;
  (void)uuidHigh;
  (void)uuidLow;
  abort();
}

int main(void) { return GRAPH_ENTRY(40, 0, 0, 0, 0, 0, 0, 0) != 42; }
