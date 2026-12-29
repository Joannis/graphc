// cc -std=c11 -O3 -Iinclude benchmarks/base64_kernels.c -o /tmp/kernels
// Each CSV row reports CPU milliseconds per operation on 8 MiB of raw data.
// Validate and unpack are measured separately. Unpack assumes valid input.
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../lib/Runtime/Memory.c"

_Noreturn void graphc_fail(int64_t code, uint64_t high, uint64_t low, uint64_t site) {
  (void)code;
  (void)high;
  (void)low;
  (void)site;
  abort();
}

enum { Raw = 8 * 1024 * 1024, Wire = (Raw + 2) / 3 * 4, Reps = 8 };

static void encode(const uint8_t *raw, uint8_t *wire) {
  gc_base64_encode(raw, Raw, wire);
}

static void validate(const uint8_t *wire, uint8_t *unused) {
  (void)unused;
  uint64_t size;
  if (gc_base64_size(wire, Wire, 1, &size) || size != Raw)
    abort();
}

static void unpack(const uint8_t *wire, uint8_t *raw) {
  gc_base64_decode(wire, 1, raw, Raw);
}

static double measure(void (*volatile operation)(const uint8_t *, uint8_t *),
                      const uint8_t *input, uint8_t *output) {
  clock_t start = clock();
  for (int i = 0; i < Reps; ++i)
    operation(input, output);
  return 1000.0 * (clock() - start) / CLOCKS_PER_SEC / Reps;
}

int main(void) {
  uint8_t *raw = malloc(Raw), *wire = malloc(Wire), *copy = malloc(Raw);
  if (!raw || !wire || !copy)
    return 125;
  uint32_t state = 17;
  for (int i = 0; i < Raw; ++i) {
    state = state * 1664525u + 1013904223u;
    raw[i] = state >> 24;
  }
  puts("encode_ms,validate_ms,unpack_ms");
  for (int i = 0; i < 12; ++i) {
    double e = measure(encode, raw, wire);
    double v = measure(validate, wire, NULL);
    double d = measure(unpack, wire, copy);
    if (memcmp(raw, copy, Raw))
      abort();
    if (i)
      printf("%.6f,%.6f,%.6f\n", e, v, d);
  }
  free(copy);
  free(wire);
  free(raw);
  return 0;
}
