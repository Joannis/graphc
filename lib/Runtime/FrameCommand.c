#ifdef GRAPHC_MAX_INPUT
static int read_snapshot(uint8_t **bytes, uint64_t *length) {
  // The host never touches unused pages. Read one extra byte to distinguish
  // an exact-limit input from an over-limit stream without reallocating.
  uint8_t *data = malloc((size_t)GRAPHC_MAX_INPUT + 1);
  if (!data)
    return gc_report(3, "{\"error\":\"memory\"}\n");
  size_t size = fread(data, 1, (size_t)GRAPHC_MAX_INPUT + 1, stdin);
  if (ferror(stdin)) {
    free(data);
    return gc_report(3, "{\"error\":\"input\"}\n");
  }
  if (size > GRAPHC_MAX_INPUT) {
    free(data);
    return gc_report(1, "{\"error\":\"limit\",\"message\":\"input exceeds 16 MiB\"}\n");
  }
  *bytes = data;
  *length = size;
  return 0;
}
#endif

// The caller owns all buffers. No partial output reaches stdout on a guard failure.
#ifdef GRAPHC_MAX_OUTPUT
static uint8_t sink[GRAPHC_MAX_OUTPUT];

static int write_output(uint64_t written) {
#ifdef GRAPHC_STANDALONE_OUTPUT
  if (gc_deferred.data) {
    uint64_t start = gc_deferred.start, size = gc_deferred.size;
    if (start > written || size > written - start)
      return 0;
    uint64_t end = start + size;
    return fwrite(sink, 1, start, stdout) == start &&
           fwrite(gc_deferred.data, 1, size, stdout) == size &&
           fwrite(sink + end, 1, written - end, stdout) == written - end;
  }
#endif
  return fwrite(sink, 1, written, stdout) == written;
}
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
  if (gc_output_setup())
    return 3;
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
  if (!authorize_native(&argc, argv))
    return 1;
  if (!native_begin())
    return gc_report(3, "{\"error\":\"native_setup\"}\n");
#endif
  if (argc != GRAPHC_COUNT + 1)
    return gc_report(1, "{\"error\":\"arity\",\"expected\":%d}\n", GRAPHC_COUNT);
  int64_t inputs[64] = {0};
  int64_t outputs[64] = {0};
#ifdef GRAPHC_MEMORY_BYTES
  if (graphc_init(&arena, arena_bytes, GRAPHC_MEMORY_BYTES, NULL, 0, NULL, 0, NULL))
    return gc_report(3, "{\"error\":\"memory\"}\n");
#endif
  unsigned at = 0;
  for (int i = 0; i < GRAPHC_COUNT; ++i) {
    const char *cursor = argv[i + 1];
    const struct spec *param = signature[i];
#ifdef GRAPHC_MEMORY_BYTES
    if (layouts[i].format) {
      int valid = read_collection(param, &layouts[i], cursor, inputs + at);
      if (valid < 0)
        return gc_report(2, "{\"error\":\"allocation\"}\n");
      if (!valid)
        return gc_report(1, "{\"error\":\"argument\",\"index\":%d}\n", i);
      at += layouts[i].width;
      continue;
    }
#endif
    if (!read_item(param, &cursor, inputs + at) || *skip(cursor))
      return gc_report(1, "{\"error\":\"argument\",\"index\":%d,\"expected\":\"%s\"}\n", i,
                       param->description);
    at += param->width;
  }
  uint8_t *data = NULL;
#ifdef GRAPHC_MAX_INPUT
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
  arena.input_stable = 1;
  arena.input = data;
  arena.length = size;
#endif
#ifdef GRAPHC_MAX_OUTPUT
  arena.sink = sink;
  arena.capacity = sizeof sink;
#ifdef GRAPHC_STANDALONE_OUTPUT
  gc_output_memory = &arena;
#endif
#endif
  GRAPHC_ENTRY(inputs, outputs, arena.input, arena.length, arena.sink, arena.capacity,
               &written, &arena);
#ifdef GRAPHC_NATIVE_COUNT
  native_finish();
#endif
  at = 0;
  for (int i = 0; i < GRAPHC_COUNT; ++i) {
    if (layouts[i].borrowed && graphc_release(&arena, (uint64_t)inputs[at])) {
      free(data);
      return gc_report(3, "{\"error\":\"invalid_owner\"}\n");
    }
    at += layouts[i].width;
  }
  if (!layouts[GRAPHC_COUNT].format && arena.live) {
    free(data);
    return gc_report(3, "{\"error\":\"invalid_owner\"}\n");
  }
#else
#ifdef GRAPHC_MAX_OUTPUT
  uint64_t written = 0;
#ifdef GRAPHC_MAX_INPUT
  GRAPHC_ENTRY(inputs, outputs, data, size, sink, sizeof(sink), &written);
#else
  GRAPHC_ENTRY(inputs, outputs, sink, sizeof(sink), &written);
#endif
#else
#ifdef GRAPHC_MAX_INPUT
  GRAPHC_ENTRY(inputs, outputs, data, size);
#else
  GRAPHC_ENTRY(inputs, outputs);
#endif
#endif
#ifdef GRAPHC_NATIVE_COUNT
  native_finish();
#endif
#endif
  const struct spec *result = signature[GRAPHC_COUNT];
  if (!valid_item(result, outputs)) {
    free(data);
    return gc_report(3, "{\"error\":\"result\"}\n");
  }
#ifdef GRAPHC_MAX_OUTPUT
  if (written > sizeof sink) {
    free(data);
    return gc_report(3, "{\"error\":\"output_limit\"}\n");
  }
#endif
#ifdef GRAPHC_NATIVE_RECORD
  record_finish();
#endif
#ifdef GRAPHC_MAX_OUTPUT
  int ok = write_output(written);
#else
  int ok = write_item(stdout, result, outputs) && putchar('\n') != EOF;
#endif
#ifdef GRAPHC_MEMORY_BYTES
  if (layouts[GRAPHC_COUNT].format &&
      (graphc_release(&arena, (uint64_t)outputs[0]) || arena.live)) {
    free(data);
    return gc_report(3, "{\"error\":\"invalid_owner\"}\n");
  }
#endif
  free(data);
  return ok && gc_flush(stdout) ? 0 : gc_output_error();
}
