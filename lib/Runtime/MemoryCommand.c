// Command adapter for dynamic arguments. The ordinary spec describes one
// inline item. This separate table describes the top-level frame slots.
struct gc_argument {
  uint64_t format;
  unsigned width, borrowed;
};
static GCMemory arena;
static uint8_t arena_bytes[GRAPHC_MEMORY_BYTES ? GRAPHC_MEMORY_BYTES : 1];

static int hex_digit(const char **cursor) {
  unsigned c;
  if (!code_point(cursor, &c))
    return -1;
  if (c >= '0' && c <= '9')
    return (int)c - '0';
  if (c >= 'a' && c <= 'f')
    return (int)c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return (int)c - 'A' + 10;
  return -1;
}

static int read_collection(const struct spec *item, const struct gc_argument *arg,
                           const char *start, int64_t *out) {
  uint64_t format = arg->format, kind = gc_kind(format);
  int bytes = kind == GC_BYTES, text = kind == GC_TEXT;
  uint64_t count = 0, owner = 0;
  // Scan twice. Reserving the exact input length gives the same allocation
  // cost and observable capacity as an invocation through the worker.
  for (int pass = 0; pass < 2; ++pass) {
    const char *p = start;
    if (bytes) {
      if (!take(&p, '{') || !take(&p, '"'))
        return 0;
      for (const char *key = "hex"; *key; ++key) {
        unsigned c;
        if (!code_point(&p, &c) || c != (unsigned)*key)
          return 0;
      }
      if (*p++ != '"' || !take(&p, ':'))
        return 0;
    }
    if (!take(&p, bytes || text ? '"' : '['))
      return 0;
    uint64_t n = 0;
    while ((bytes || text) ? *p != '"' : !take(&p, ']')) {
      int64_t words[GC_MAX_LANES] = {0};
      if (text) {
        unsigned c;
        if (!code_point(&p, &c))
          return 0;
        words[0] = c;
      } else if (bytes) {
        int a = hex_digit(&p);
        if (a < 0)
          return 0;
        int b = hex_digit(&p);
        if (b < 0)
          return 0;
        words[0] = a * 16 + b;
      } else if ((n && !take(&p, ',')) || !read_item(item, &p, words)) {
        return 0;
      }
      if (pass) {
        uint64_t frame[GC_FRAME_WORDS] = {format, owner, 0, UINT64_MAX};
        memcpy(frame + 4, words, item->width * sizeof(int64_t));
        if (graphc_dispatch(&arena, gc_keys(format) ? GC_INSERT : GC_PUSH, frame) ||
            !frame[0])
          return 0;
      }
      ++n;
    }
    if (bytes || text)
      ++p;
    if ((bytes && !take(&p, '}')) || *skip(p))
      return 0;
    if (!pass) {
      count = n;
      if (gc_alloc(&arena, format, count, &owner))
        return -1;
    }
  }
  out[0] = (int64_t)owner;
  if (arg->width == 3) {
    out[1] = 0;
    out[2] = (int64_t)count;
  }
  return 1;
}

// Validate the entire return before committing even the first output byte.
static int collection_result(const struct spec *item, uint64_t format, uint64_t owner,
                             int print) {
  uint64_t frame[GC_FRAME_WORDS] = {format, owner, 0, UINT64_MAX};
  if (graphc_dispatch(&arena, GC_LENGTH, frame))
    return 0;
  uint64_t count = frame[0];
#ifndef GRAPHC_MAX_OUTPUT
  int bytes = gc_kind(format) == GC_BYTES, text = gc_kind(format) == GC_TEXT;
  if (print)
    fputs(bytes ? "{\"hex\":\"" : text ? "\"" : "[", stdout);
#else
  (void)print;
#endif
  for (uint64_t i = 0; i < count; ++i) {
    frame[0] = format;
    frame[1] = owner;
    frame[2] = 0;
    frame[3] = UINT64_MAX;
    frame[4] = i;
    if (graphc_dispatch(&arena, GC_AT, frame))
      return 0;
    int64_t words[GC_MAX_LANES];
    memcpy(words, frame, item->width * sizeof(int64_t));
    if (!valid_item(item, words))
      return 0;
#ifndef GRAPHC_MAX_OUTPUT
    if (print) {
      if (bytes)
        printf("%02x", (unsigned)words[0]);
      else if (text)
        write_point((unsigned)words[0]);
      else {
        if (i)
          putchar(',');
        write_item(item, words);
      }
    }
#endif
  }
#ifndef GRAPHC_MAX_OUTPUT
  if (print)
    fputs(bytes ? "\"}" : text ? "\"" : "]", stdout);
#endif
  return 1;
}
