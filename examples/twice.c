// Link with the library exported from release.json plus release-api.json.
#include "graphc.h"
#include <inttypes.h>
#include <stdio.h>

int main(void) {
  int64_t answer = graphc_export_twice(40);
  printf("%" PRId64 "\n", answer);
  return answer != 42 || graphc_export_inc(41) != answer;
}
