// Each owner spec has one child describing its physical row. Nested owner
// fields recurse through the same parser as top-level arguments.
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

// During a sizing scan children are only scanned. Materialization of a
// child starts during the parent's second pass, bounding work by depth.
static int scanning, allocation_error;
static int read_owner(const struct spec *type, const char **cursor, int64_t *out) {
  const struct spec *item = type->parts[0];
  uint64_t format = type->format, kind = gc_kind(format);
  if (kind == GC_RECORD) {
    uint64_t frame[GC_FRAME_WORDS] = {format, type->owners};
    int64_t fields[GC_MAX_LANES] = {0};
    if (!read_item(item, cursor, fields))
      return 0;
    if (!scanning) {
      memcpy(frame + 2, fields, item->width * sizeof(int64_t));
      int status = graphc_dispatch(&arena, GC_RECORD_INIT, frame);
      if (status) {
        allocation_error = status == GC_ALLOCATION;
        return 0;
      }
      out[0] = (int64_t)frame[0];
    }
    return 1;
  }
  int skip_data = scanning;
  int bytes = kind == GC_BYTES, text = kind == GC_TEXT;
  uint64_t count = 0, owner = 0;
  // Scan twice. Reserving the exact input length gives the same allocation
  // cost and observable capacity as an invocation through the worker.
  for (int pass = 0; pass < 2; ++pass) {
    scanning = !pass;
    const char *p = *cursor;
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
        int status = graphc_dispatch(&arena, gc_keys(format) ? GC_INSERT : GC_PUSH, frame);
        if (status || !frame[0]) {
          allocation_error = status == GC_ALLOCATION;
          return 0;
        }
      }
      ++n;
    }
    if (bytes || text)
      ++p;
    if (bytes && !take(&p, '}'))
      return 0;
    if (skip_data) {
      *cursor = p;
      return 1;
    }
    if (!pass) {
      count = n;
      int status = gc_alloc(&arena, format, count, &owner);
      if (status) {
        allocation_error = status == GC_ALLOCATION;
        return 0;
      }
    } else {
      *cursor = p;
    }
  }
  out[0] = (int64_t)owner;
  return 1;
}

static int read_collection(const struct spec *type, const struct gc_argument *arg,
                           const char *start, int64_t *out) {
  if (!read_owner(type, &start, out) || *skip(start))
    return allocation_error ? -1 : 0;
  if (arg->width == 3) {
    uint64_t frame[GC_FRAME_WORDS] = {arg->format, (uint64_t)out[0], 0, UINT64_MAX};
    if (graphc_dispatch(&arena, GC_LENGTH, frame))
      return 0;
    out[1] = 0;
    out[2] = (int64_t)frame[0];
  }
  return 1;
}

// Validate the entire return before committing even the first output byte.
static int collection_result(const struct spec *type, uint64_t owner, FILE *out) {
  uint64_t format = type->format, slot;
  GCBlock block;
  if (!gc_find(&arena, owner, &block, &slot) || gc_plain_format(block.format) != format ||
      block.owners != type->owners)
    return 0;
  uint64_t count = block.count;
  const struct spec *item = type->parts[0];
  int record = gc_kind(format) == GC_RECORD;
  if ((record && count != 1) || item->width != gc_lanes(format))
    return 0;
#if !defined(GRAPHC_MAX_OUTPUT) || defined(GRAPHC_NATIVE_RECORD)
  int bytes = gc_kind(format) == GC_BYTES, text = gc_kind(format) == GC_TEXT;
  if (out && !record && fputs(bytes ? "{\"hex\":\"" : text ? "\"" : "[", out) == EOF)
    return 0;
#else
  if (out)
    return 0;
#endif
  for (uint64_t i = 0; i < count; ++i) {
    int64_t words[GC_MAX_LANES];
    for (unsigned j = 0; j < item->width; ++j) {
      uint64_t word = gc_lane(gc_read_items(&arena, &block, i), block.format, j);
      memcpy(words + j, &word, 8);
    }
    if (!out && !valid_item(item, words))
      return 0;
#if !defined(GRAPHC_MAX_OUTPUT) || defined(GRAPHC_NATIVE_RECORD)
    if (out) {
      if (bytes) {
        if (fprintf(out, "%02x", (unsigned)words[0]) < 0)
          return 0;
      } else if (text) {
        if (!write_point(out, (unsigned)words[0]))
          return 0;
      } else if ((i && fputc(',', out) == EOF) || !write_item(out, item, words))
        return 0;
    }
#endif
  }
#if !defined(GRAPHC_MAX_OUTPUT) || defined(GRAPHC_NATIVE_RECORD)
  if (out && !record && fputs(bytes ? "\"}" : text ? "\"" : "]", out) == EOF)
    return 0;
#endif
  return 1;
}
