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

#ifdef GRAPHC_MEMORY_BYTES
extern void GRAPHC_ENTRY(const int64_t *, int64_t *, const uint8_t *, uint64_t, uint8_t *,
                         uint64_t, uint64_t *, GCMemory *);
#elif defined(GRAPHC_MAX_INPUT) && defined(GRAPHC_MAX_OUTPUT)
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
#ifdef GRAPHC_TASK_RUNTIME_H
  if (argc == GRAPHC_COUNT + 2 && !strcmp(argv[1], "--task-stats")) {
    gc_report_tasks = 1;
    --argc;
    ++argv;
  }
#endif
#ifdef GRAPHC_OPTION_COUNT
  if (!authorize_options(&argc, argv))
    return 1;
#endif
#ifdef GRAPHC_NATIVE_COUNT
  if (!authorize_native(&argc, argv) || !native_begin())
    return 1;
#endif
  if (argc != GRAPHC_COUNT + 1) {
    fprintf(stderr, "{\"error\":\"arity\",\"expected\":%d}\n", GRAPHC_COUNT);
    return 1;
  }
  int64_t inputs[64] = {0};
  int64_t outputs[64] = {0};
#ifdef GRAPHC_MEMORY_BYTES
  if (graphc_init(&arena, arena_bytes, GRAPHC_MEMORY_BYTES, NULL, 0, NULL, 0, NULL))
    return 3;
#endif
  unsigned at = 0;
  for (int i = 0; i < GRAPHC_COUNT; ++i) {
    const char *cursor = argv[i + 1];
    const struct spec *param = signature[i];
#ifdef GRAPHC_MEMORY_BYTES
    if (layouts[i].format) {
      int valid = read_collection(param, &layouts[i], cursor, inputs + at);
      if (valid < 0) {
        fputs("{\"error\":\"allocation\"}\n", stderr);
        return 2;
      }
      if (!valid) {
        fprintf(stderr, "{\"error\":\"argument\",\"index\":%d}\n", i);
        return 1;
      }
      at += layouts[i].width;
      continue;
    }
#endif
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
#ifdef GRAPHC_NATIVE_RECORD
  record_begin();
#endif
#ifdef GRAPHC_MEMORY_BYTES
  uint64_t written = 0;
  arena.written = &written;
#ifdef GRAPHC_MAX_INPUT
  arena.input = data;
  arena.length = size;
#endif
#ifdef GRAPHC_MAX_OUTPUT
  arena.sink = sink;
  arena.capacity = sizeof sink;
#endif
  GRAPHC_ENTRY(inputs, outputs, arena.input, arena.length, arena.sink, arena.capacity,
               &written, &arena);
#ifdef GRAPHC_NATIVE_COUNT
  native_finish();
#endif
#ifdef GRAPHC_MAX_INPUT
  free(data);
#endif
  at = 0;
  for (int i = 0; i < GRAPHC_COUNT; ++i) {
    if (layouts[i].borrowed && graphc_release(&arena, (uint64_t)inputs[at]))
      return 3;
    at += layouts[i].width;
  }
  const struct spec *result = signature[GRAPHC_COUNT];
  uint64_t format = layouts[GRAPHC_COUNT].format;
  if (!format && arena.live)
    return 3;
  if (format) {
    if (!collection_result(result, (uint64_t)outputs[0], 0))
      return 3;
#ifdef GRAPHC_NATIVE_RECORD
    record_finish();
#endif
#ifndef GRAPHC_MAX_OUTPUT
    if (!collection_result(result, (uint64_t)outputs[0], 1))
      return 3;
    putchar('\n');
#endif
    if (graphc_release(&arena, (uint64_t)outputs[0]) || arena.live)
      return 3;
#ifdef GRAPHC_MAX_OUTPUT
    if (written > sizeof(sink) || fwrite(sink, 1, written, stdout) != written)
      return 3;
#endif
    return fflush(stdout) == EOF || ferror(stdout) ? 3 : 0;
  }
#else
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
#ifdef GRAPHC_NATIVE_COUNT
  native_finish();
#endif
#endif
  if (!valid_item(result, outputs))
    return 3;
#ifdef GRAPHC_NATIVE_RECORD
  record_finish();
#endif
#ifdef GRAPHC_MAX_OUTPUT
  if (written > sizeof(sink) || fwrite(sink, 1, written, stdout) != written)
    return 3;
#else
  write_item(stdout, result, outputs);
  putchar('\n');
#endif
  return fflush(stdout) == EOF || ferror(stdout) ? 3 : 0;
}
