// Shared by the compiler, the isolated worker and the standalone C adapter.
// A layout identifies storage dimensions. Semantic type equality additionally
// checks all component types, labels and signedness in the graph.
#ifndef GRAPHC_STORAGE_H
#define GRAPHC_STORAGE_H
#include <stdint.h>

enum {
  GC_VECTOR = 1,
  GC_TEXT = 2,
  GC_BYTES = 3,
  GC_MAP = 4,
  GC_SET = 5,
  GC_RECORD = 6,
  GC_OWNS_KEY = 1 << 24,
  GC_OWNS_ITEM = 1 << 25,
  GC_MAX_DEPTH = 8,
  GC_MAX_LANES = 64,
  GC_FRAME_WORDS = GC_MAX_LANES + 8,
  GC_DESCRIPTOR_BYTES = 48,
  GC_MAX_IO_BYTES = 16 * 1024 * 1024,
  GC_DEFAULT_BYTES = 32 * 1024 * 1024,
  GC_MAX_BYTES = 128 * 1024 * 1024
};
static inline uint64_t gc_format(uint64_t kind, uint64_t lanes, uint64_t keys) {
  return kind | (lanes << 8) | (keys << 16);
}
static inline uint64_t gc_kind(uint64_t format) { return format & 255; }
static inline uint64_t gc_lanes(uint64_t format) { return (format >> 8) & 255; }
static inline uint64_t gc_keys(uint64_t format) { return (format >> 16) & 255; }
static inline int gc_nested(uint64_t format) {
  return gc_kind(format) == GC_RECORD || (format & (GC_OWNS_KEY | GC_OWNS_ITEM));
}
static inline uint64_t gc_owners(uint64_t format) {
  return (uint64_t)!!(format & GC_OWNS_KEY) |
         ((format & GC_OWNS_ITEM) ? UINT64_C(1) << gc_keys(format) : 0);
}
static inline int gc_valid_format(uint64_t format) {
  uint64_t n = gc_lanes(format), k = gc_keys(format);
  int key = !!(format & GC_OWNS_KEY), item = !!(format & GC_OWNS_ITEM);
  if (!n || n > GC_MAX_LANES || format >> 26 || (key && k != 1) || (item && n != k + 1))
    return 0;
  switch (gc_kind(format)) {
  case GC_RECORD:
    return k == 0 && !item;
  case GC_VECTOR:
    return k == 0;
  case GC_BYTES:
  case GC_TEXT:
    return n == 1 && k == 0 && !item;
  case GC_MAP:
    return k && k < n;
  case GC_SET:
    return k == n;
  default:
    return 0;
  }
}
static inline uint64_t gc_stride(uint64_t format) {
  switch (gc_kind(format)) {
  case GC_BYTES:
    return 1;
  case GC_TEXT:
    return 4;
  default:
    return 8 * gc_lanes(format);
  }
}

// Tables store dense elements followed by 2*capacity uint32 buckets.
static inline uint64_t gc_cost(uint64_t format) {
  return gc_stride(format) + (gc_keys(format) ? 2 * sizeof(uint32_t) : 0);
}

// Private runtime commands. No command, layout tag, ticket or address
// is supplied by a graph expression.
enum {
  GC_ALLOC = 1,
  GC_TRY_ALLOC,
  GC_DROP,
  GC_BORROW,
  GC_SLICE,
  GC_LENGTH,
  GC_CAPACITY,
  GC_AT,
  GC_PUT,
  GC_PUSH,
  GC_TRY_PUSH,
  GC_EXTEND,
  GC_TRY_EXTEND,
  GC_RESERVE,
  GC_TRY_RESERVE,
  GC_INSERT,
  GC_TRY_INSERT,
  GC_REMOVE,
  GC_CONTAINS,
  GC_GET,
  GC_GET_OR,
  GC_SORT,
  GC_CLEAR,
  GC_EMIT,
  GC_LIMIT,
  GC_USED,
  GC_PEAK,
  GC_RECORD_INIT,
  GC_TRY_RECORD,
  GC_FIELD,
  GC_PUT_FIELD,
  GC_UTF8,
  GC_TRY_UTF8,
  GC_BASE64_ENCODE,
  GC_BASE64_DECODE,
  GC_BASE64_DECODE_INTO
};
enum { GC_UNSIGNED = 0, GC_SIGNED, GC_FLOAT32, GC_FLOAT64, GC_LEXICAL, GC_BOXED = 8 };
#endif
