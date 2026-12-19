// Version 1 scalar command adapter. The compiler supplies an entry symbol
// derived from a UUID and a signature consisting only of 'i' and 'b'.
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int64_t GRAPHC_ENTRY(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                            int64_t);

static int parse_scalar(const char *text, char type, int64_t *value) {
  if (type == 'b') {
    if (!strcmp(text, "true") || !strcmp(text, "false")) {
      *value = text[0] == 't';
      return 1;
    }
    return 0;
  }
  const char *first = text + (text[0] == '-');
  if (*first < '0' || *first > '9' || (*first == '0' && first[1]))
    return 0;
  errno = 0;
  char *end;
  intmax_t n = strtoimax(text, &end, 10);
  if (errno || *end || n < INT64_MIN || n > INT64_MAX)
    return 0;
  *value = (int64_t)n;
  return 1;
}

int main(int argc, char **argv) {
  static const char types[] = GRAPHC_PARAMS;
  const int count = (int)sizeof(types) - 1;
  if (gc_output_setup())
    return 3;
  if (argc != count + 1)
    return gc_report(1, "{\"error\":\"arity\",\"expected\":%d}\n", count);
  int64_t a[8] = {0};
  for (int i = 0; i < count; ++i) {
    if (!parse_scalar(argv[i + 1], types[i], &a[i]))
      return gc_report(1, "{\"error\":\"argument\",\"index\":%d,\"expected\":\"%s\"}\n", i,
                       types[i] == 'i' ? "i64" : "bool");
  }
  int64_t value = GRAPHC_ENTRY(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
  if (GRAPHC_RETURNS_BOOL && (uint64_t)value > 1)
    return gc_report(3, "{\"error\":\"result\"}\n");
  int rc =
      GRAPHC_RETURNS_BOOL ? puts(value ? "true" : "false") : printf("%" PRId64 "\n", value);
  return rc < 0 || !gc_flush(stdout) ? gc_output_error() : 0;
}
