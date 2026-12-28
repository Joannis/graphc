// Runtime ABI for owned collections. The arena and I/O buffers belong to the
// host. They must be disjoint and stay alive until the invocation completes.
#ifndef GRAPHC_MEMORY_H
#define GRAPHC_MEMORY_H
#ifndef GRAPHC_STORAGE_H
#include "graphc/Semantics/Storage.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif
// Runtime-private scratch for one command. The source and destination may
// both need resolution during a bulk copy. No address survives relocation.
typedef struct {
  uint64_t ticket, format, offset, count, capacity,
      owners; // Bit i marks an owned child at lane i.
} GCBlock;
typedef struct {
  GCBlock block;
  uint64_t index, start, count;
  int whole, input;
} GCView;

typedef struct {
  uint8_t *region;
  uint64_t budget, payload, live, peak, allocations;
  // Set only when the input backing survives every owner in this arena.
  int input_stable;
  const uint8_t *input;
  uint64_t length;
  uint8_t *sink;
  uint64_t capacity, *written;
  GCView target, source;
} GCMemory;

enum {
  GC_ASSERTION = 2,
  GC_BOUNDS = 4,
  GC_BYTE_RANGE = 6,
  GC_OUTPUT_LIMIT = 7,
  GC_UNICODE = 9,
  GC_ALLOCATION = 11,
  GC_INVALID_OWNER = 12,
  GC_MISSING_KEY = 13,
  GC_CAPABILITY_LIMIT = 14
};

int graphc_init(GCMemory *, uint8_t *region, uint64_t bytes, const uint8_t *input,
                uint64_t length, uint8_t *sink, uint64_t capacity, uint64_t *written);
uint64_t graphc_used(const GCMemory *);
int graphc_release(GCMemory *, uint64_t ticket);
// Host-generated physical layouts are trusted constants. Children are in
// ascending order of the set bits in owners.
typedef struct GCLayout {
  uint64_t format, owners;
  const struct GCLayout *const *children;
} GCLayout;
int graphc_matches(const GCMemory *, const GCLayout *, uint64_t ticket, uint64_t start,
                   uint64_t count);
int graphc_related(const GCMemory *, uint64_t first, uint64_t second);
// Host transport uses packed bytes, big-endian scalar values for text and
// big-endian 64-bit graph words for each lane of inline collection elements.
int graphc_import(GCMemory *, uint64_t format, const uint8_t *data, uint64_t size,
                  uint64_t *ticket);
int graphc_export(const GCMemory *, uint64_t format, uint64_t ticket, uint8_t *data,
                  uint64_t capacity, uint64_t *size);
// Bounded external transfers. Copy only the referenced slice. Wire values
// contain bytes, strict UTF-8 or big-endian i64 lanes, never descriptors.
int graphc_copy_view(const GCMemory *, uint64_t kind, const int64_t descriptor[3],
                     uint8_t *data, uint64_t capacity, uint64_t *size);
int graphc_own_buffer(GCMemory *, uint64_t kind, const uint8_t *data, uint64_t size,
                      int64_t *slot);
// Internal bridge callers supply a full command frame. Sorting reuses its
// first GC_MAX_LANES words for swapping two elements.
int graphc_dispatch(GCMemory *, uint64_t command, uint64_t frame[GC_FRAME_WORDS]);
void graphc_memory(GCMemory *, uint64_t command, uint64_t high, uint64_t low, uint64_t site,
                   uint64_t *frame);
#ifdef __cplusplus
}
#endif
#endif
