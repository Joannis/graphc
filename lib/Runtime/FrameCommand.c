#ifdef GRAPHC_MAX_INPUT
static int read_snapshot(uint8_t **bytes, uint64_t *length) {
  size_t capacity = 8192, size = 0;
  uint8_t *data = NULL;
  for (;;) {
    uint8_t *next = (uint8_t *)realloc(data, capacity);
    if (!next) {
      free(data);
      fputs("{\"error\":\"memory\"}\n", stderr);
      return 3;
    }
    data = next;
    size += fread(data + size, 1, capacity - size, stdin);
    if (ferror(stdin)) {
      free(data);
      fputs("{\"error\":\"input\"}\n", stderr);
      return 3;
    }
    if (size > GRAPHC_MAX_INPUT) {
      free(data);
      fputs("{\"error\":\"limit\",\"message\":\"input exceeds 16 MiB\"}\n", stderr);
      return 1;
    }
    if (feof(stdin))
      break;
    capacity *= 2;
    if (capacity > GRAPHC_MAX_INPUT)
      capacity = GRAPHC_MAX_INPUT + 1;
  }
  *bytes = data;
  *length = size;
  return 0;
}
#endif

// The caller owns all buffers. No partial output reaches stdout on a guard failure.
#ifdef GRAPHC_MAX_OUTPUT
static uint8_t sink[GRAPHC_MAX_OUTPUT];
#endif

#if defined(GRAPHC_MAX_INPUT) && defined(GRAPHC_MAX_OUTPUT)
extern void GRAPHC_ENTRY(const int64_t *, int64_t *, const uint8_t *, uint64_t, uint8_t *,
                         uint64_t, uint64_t *);
#elif defined(GRAPHC_MAX_OUTPUT)
extern void GRAPHC_ENTRY(const int64_t *, int64_t *, uint8_t *, uint64_t, uint64_t *);
#elif defined(GRAPHC_MAX_INPUT)
extern void GRAPHC_ENTRY(const int64_t *, int64_t *, const uint8_t *, uint64_t);
#else
extern void GRAPHC_ENTRY(const int64_t *, int64_t *);
#endif

int main(int argc, char **argv) {
  if (argc != GRAPHC_COUNT + 1) {
    fprintf(stderr, "{\"error\":\"arity\",\"expected\":%d}\n", GRAPHC_COUNT);
    return 1;
  }
  int64_t inputs[64] = {0};
  int64_t outputs[64] = {0};
  unsigned at = 0;
  for (int i = 0; i < GRAPHC_COUNT; ++i) {
    const char *cursor = argv[i + 1];
    const struct spec *param = signature[i];
    if (!read_item(param, &cursor, inputs + at) || *skip(cursor)) {
      fprintf(stderr, "{\"error\":\"argument\",\"index\":%d,\"expected\":\"%s\"}\n", i,
              param->description);
      return 1;
    }
    at += param->width;
  }
#ifdef GRAPHC_MAX_INPUT
  uint8_t *data;
  uint64_t size;
  int error = read_snapshot(&data, &size);
  if (error)
    return error;
#endif
#ifdef GRAPHC_MAX_OUTPUT
  uint64_t written = 0;
#ifdef GRAPHC_MAX_INPUT
  GRAPHC_ENTRY(inputs, outputs, data, size, sink, sizeof(sink), &written);
  free(data);
#else
  GRAPHC_ENTRY(inputs, outputs, sink, sizeof(sink), &written);
#endif
#else
#ifdef GRAPHC_MAX_INPUT
  GRAPHC_ENTRY(inputs, outputs, data, size);
  free(data);
#else
  GRAPHC_ENTRY(inputs, outputs);
#endif
#endif
  const struct spec *result = signature[GRAPHC_COUNT];
  if (!valid_item(result, outputs))
    return 3;
#ifdef GRAPHC_MAX_OUTPUT
  if (written > sizeof(sink) || fwrite(sink, 1, written, stdout) != written)
    return 3;
#else
  write_item(result, outputs);
  putchar('\n');
#endif
  return fflush(stdout) == EOF || ferror(stdout) ? 3 : 0;
}
