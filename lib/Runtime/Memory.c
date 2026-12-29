// Allocation-free after initialization. This source is shared by the isolated
// worker and generated C hosts. All unaligned arena I/O goes through memcpy.
#ifndef GRAPHC_MEMORY_H
#include "Memory.h"
#endif
#include <string.h>
#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(GRAPHC_BASE64_FORCE_SCALAR)
#include <arm_neon.h>
#define GC_BASE64_NEON 1
#elif defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) &&                    \
    !defined(GRAPHC_BASE64_FORCE_SCALAR)
#include <immintrin.h>
#define GC_BASE64_SSSE3 1
#endif

_Static_assert(sizeof(GCBlock) == GC_DESCRIPTOR_BYTES,
               "unexpected collection descriptor size");

// Check the host-supplied spans before touching the context or the output
// counter. Avoid adding byte counts to addresses or comparing unrelated
// pointers directly. The host still owns and vouches for each backing span.
// Private block representation bits. Wire formats and command frames use
// the canonical layout tag even when the arena stores a compact payload.
#define GC_ASCII (UINT64_C(1) << 26)
#define GC_INPUT_ASCII (UINT64_C(1) << 27)

static uint64_t gc_plain_format(uint64_t format) {
  return format & ~(GC_ASCII | GC_INPUT_ASCII);
}

static uint64_t gc_block_stride(uint64_t format) {
  return format & GC_ASCII ? 1 : gc_stride(format);
}

static uint64_t gc_block_cost(uint64_t format) {
  return format & GC_ASCII ? 1 : gc_cost(format);
}

// An input-backed block uses its capacity slot for the input offset. An
// empty view owns no input bytes and instead keeps its reserved capacity.
static uint64_t gc_capacity(const GCBlock *block) {
  return (block->format & GC_INPUT_ASCII) && block->count ? block->count : block->capacity;
}

static uint64_t gc_block_size(const GCBlock *block) {
  return (block->format & GC_INPUT_ASCII) ? 0
                                          : block->capacity * gc_block_cost(block->format);
}

static uint32_t gc_scalar(const uint8_t *data, uint64_t stride) {
  if (stride == 1)
    return *data;
  uint32_t value;
  memcpy(&value, data, sizeof value);
  return value;
}

typedef struct {
  const void *base;
  uint64_t size;
} GCSpan;

static int gc_disjoint(const GCSpan *spans, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    if (!spans[i].size)
      continue;
    uintptr_t a = (uintptr_t)spans[i].base;
    if (!a || spans[i].size - 1 > UINTPTR_MAX - a)
      return 0;
    for (size_t j = 0; j < i; ++j) {
      if (!spans[j].size)
        continue;
      uintptr_t b = (uintptr_t)spans[j].base;
      if (a <= b ? b - a < spans[i].size : a - b < spans[j].size)
        return 0;
    }
  }
  return 1;
}

int graphc_init(GCMemory *m, uint8_t *region, uint64_t bytes, const uint8_t *input,
                uint64_t length, uint8_t *sink, uint64_t capacity, uint64_t *written) {
  const GCSpan spans[] = {{m, sizeof *m},
                          {region, bytes},
                          {input, length},
                          {sink, capacity},
                          {written, written ? sizeof *written : 0}};
  if (bytes > GC_MAX_BYTES || length > GC_MAX_IO_BYTES || capacity > GC_MAX_IO_BYTES ||
      (capacity && !written) || !gc_disjoint(spans, sizeof spans / sizeof *spans))
    return GC_INVALID_OWNER;
  *m = (GCMemory){.region = region,
                  .budget = bytes,
                  .input = input,
                  .length = length,
                  .sink = sink,
                  .capacity = capacity,
                  .written = written};
  if (written)
    *written = 0;
  return 0;
}

uint64_t graphc_used(const GCMemory *m) { return m->payload + m->live * sizeof(GCBlock); }

static void gc_account(GCMemory *m) {
  uint64_t used = graphc_used(m);
  if (used > m->peak)
    m->peak = used;
}

// Payloads grow up from byte zero. The table grows down from the end, in
// increasing ticket order. There are no free-list holes or reusable tickets.
// Moving bytes cannot invalidate a view, which stores an element offset.
static uint8_t *gc_slot(const GCMemory *m, uint64_t index) {
  return m->region + (m->budget - (index + 1) * sizeof(GCBlock));
}

static void gc_load(const GCMemory *m, uint64_t index, GCBlock *out) {
  memcpy(out, gc_slot(m, index), sizeof *out);
}

static void gc_save(GCMemory *m, uint64_t index, const GCBlock *b) {
  memcpy(gc_slot(m, index), b, sizeof *b);
}

static int gc_find(const GCMemory *m, uint64_t ticket, GCBlock *b, uint64_t *index) {
  uint64_t low = 0, high = m->live;
  while (low < high) {
    uint64_t mid = low + (high - low) / 2;
    gc_load(m, mid, b);
    if (b->ticket == ticket) {
      *index = mid;
      return b->format != 0;
    }
    if (b->ticket < ticket)
      low = mid + 1;
    else
      high = mid;
  }
  return 0;
}

#ifdef GRAPHC_STANDALONE_OUTPUT
// Only the generated one-shot host opts in. Its input, arena and sink
// outlive the invocation and the final fwrite. Public arena layout stays fixed.
static GCMemory *gc_output_memory;
static struct {
  const uint8_t *data;
  uint64_t start, size;
} gc_deferred;
#endif

static void gc_flush_deferred(GCMemory *m) {
#ifdef GRAPHC_STANDALONE_OUTPUT
  if (m == gc_output_memory && gc_deferred.data) {
    memcpy(m->sink + gc_deferred.start, gc_deferred.data, gc_deferred.size);
    gc_deferred.data = NULL;
  }
#else
  (void)m;
#endif
}

static int gc_alloc(GCMemory *m, uint64_t format, uint64_t capacity, uint64_t *ticket) {
  *ticket = 0;
  if (!gc_valid_format(gc_plain_format(format)))
    return GC_INVALID_OWNER;
  uint64_t freeBytes = m->budget - graphc_used(m);
  if (freeBytes < sizeof(GCBlock) ||
      (!(format & GC_INPUT_ASCII) &&
       capacity > (freeBytes - sizeof(GCBlock)) / gc_block_cost(format)) ||
      m->allocations >= INT64_MAX)
    return GC_ALLOCATION;
  // Payload or descriptor reuse may overwrite bytes staged by a dropped owner.
  gc_flush_deferred(m);
  GCBlock b = {++m->allocations, format, m->payload, 0, capacity, gc_owners(format)};
  if (gc_keys(format))
    memset(m->region + b.offset + gc_stride(format) * capacity, 0,
           capacity * 2 * sizeof(uint32_t));
  gc_save(m, m->live++, &b);
  m->payload += gc_block_size(&b);
  gc_account(m);
  *ticket = b.ticket;
  return 0;
}

static uint64_t gc_word(const uint8_t *p) {
  uint64_t value;
  memcpy(&value, p, sizeof value);
  return value;
}

// Mark an ownership subtree without moving any of its siblings. Reclaim
// the whole batch in one stable compaction. Tickets stay sorted, including
// during marking, so stale/duplicate child edges are detected.
static int gc_mark(GCMemory *, uint64_t, unsigned, uint64_t *);

static int gc_children(GCMemory *m, const uint8_t *row, uint64_t mask, unsigned depth,
                       uint64_t *first) {
  for (unsigned lane = 0; mask; mask >>= 1, ++lane)
    if ((mask & 1) && gc_mark(m, gc_word(row + 8 * lane), depth + 1, first))
      return GC_INVALID_OWNER;
  return 0;
}

static int gc_mark(GCMemory *m, uint64_t ticket, unsigned depth, uint64_t *first) {
  GCBlock b;
  uint64_t index;
  if (depth > GC_MAX_DEPTH || !gc_find(m, ticket, &b, &index))
    return GC_INVALID_OWNER;
  uint64_t stride = gc_stride(b.format);
  b.format = 0;
  gc_save(m, index, &b);
  if (index < *first)
    *first = index;
  if (b.owners)
    for (uint64_t i = 0; i < b.count; ++i)
      if (gc_children(m, m->region + b.offset + i * stride, b.owners, depth, first))
        return GC_INVALID_OWNER;
  return 0;
}

static void gc_sweep(GCMemory *m, uint64_t first) {
  if (first == m->live)
    return;
  GCBlock b;
  gc_load(m, first, &b);
  uint64_t offset = b.offset, next = first;
  for (uint64_t i = first + 1; i < m->live; ++i) {
    gc_load(m, i, &b);
    if (!b.format)
      continue;
    uint64_t size = gc_block_size(&b);
    if (size && b.offset != offset) {
      gc_flush_deferred(m);
      memmove(m->region + offset, m->region + b.offset, size);
    }
    b.offset = offset;
    gc_save(m, next++, &b);
    offset += size;
  }
  m->live = next;
  m->payload = offset;
}

int graphc_release(GCMemory *m, uint64_t ticket) {
  uint64_t first = m->live;
  if (gc_mark(m, ticket, 0, &first))
    return GC_INVALID_OWNER;
  gc_sweep(m, first);
  return 0;
}

static int gc_discard_rows(GCMemory *m, const uint8_t *row, uint64_t mask, uint64_t count,
                           uint64_t stride) {
  uint64_t first = m->live;
  for (uint64_t i = 0; i < count; ++i)
    if (gc_children(m, row + i * stride, mask, 0, &first))
      return GC_INVALID_OWNER;
  gc_sweep(m, first);
  return 0;
}

static int gc_discard(GCMemory *m, const uint8_t *row, uint64_t mask) {
  return gc_discard_rows(m, row, mask, 1, 0);
}

// Finish the write before relocating any storage. The new row can refer
// to descriptors on either side of the children it replaces.
static int gc_replace(GCMemory *m, uint8_t *dst, const void *src, const GCBlock *b) {
  uint64_t first = m->live;
  if (gc_children(m, dst, b->owners, 0, &first))
    return GC_INVALID_OWNER;
  memcpy(dst, src, gc_stride(b->format));
  gc_sweep(m, first);
  return 0;
}

typedef struct {
  const uint8_t *data;
  uint64_t size, stride;
} GCKey;

static const uint8_t *gc_read_items(const GCMemory *m, const GCBlock *b, uint64_t i) {
  if ((b->format & GC_INPUT_ASCII) && b->count)
    return m->input + b->capacity + i;
  return m->region + b->offset + gc_block_stride(b->format) * i;
}

static GCKey gc_string_key(const GCMemory *m, uint64_t ticket) {
  GCBlock text;
  uint64_t index;
  if (!gc_find(m, ticket, &text, &index) || gc_kind(text.format) != GC_TEXT)
    return (GCKey){0};
  return (GCKey){gc_read_items(m, &text, 0), text.count, gc_block_stride(text.format)};
}

static GCKey gc_key(const GCMemory *m, const GCBlock *b, const uint8_t *row) {
  if (b->format & GC_OWNS_KEY)
    return gc_string_key(m, gc_word(row));
  return (GCKey){row, gc_keys(b->format) * 8, 0};
}

static uint64_t gc_hash(GCKey key) {
  uint64_t hash = UINT64_C(0x9e3779b97f4a7c15);
  uint64_t step = key.stride ? 2 : 8;
  for (uint64_t i = 0; i < key.size; i += step) {
    if (key.stride) {
      hash ^= gc_scalar(key.data + i * key.stride, key.stride);
      if (i + 1 < key.size)
        hash ^= (uint64_t)gc_scalar(key.data + (i + 1) * key.stride, key.stride) << 32;
    } else {
      hash ^= gc_word(key.data + i);
    }
    hash = (hash ^ (hash >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    hash = (hash ^ (hash >> 27)) * UINT64_C(0x94d049bb133111eb);
    hash ^= hash >> 31;
  }
  return hash ^ key.size;
}

static int gc_same_key(GCKey a, GCKey b) {
  if (a.size != b.size)
    return 0;
  if (a.stride == b.stride)
    return !a.size || !memcmp(a.data, b.data, a.size * (a.stride ? a.stride : 1));
  for (uint64_t i = 0; i < a.size; ++i)
    if (gc_scalar(a.data + i * a.stride, a.stride) !=
        gc_scalar(b.data + i * b.stride, b.stride))
      return 0;
  return 1;
}

static uint8_t *gc_bucket(const GCMemory *m, const GCBlock *b, uint64_t slot) {
  return m->region + b->offset + gc_stride(b->format) * b->capacity + slot * 4;
}

static uint32_t gc_entry(const GCMemory *m, const GCBlock *b, uint64_t slot) {
  uint32_t entry;
  memcpy(&entry, gc_bucket(m, b, slot), sizeof entry);
  return entry;
}

static void gc_index(GCMemory *m, const GCBlock *b, uint64_t slot, uint32_t entry) {
  memcpy(gc_bucket(m, b, slot), &entry, sizeof entry);
}

static uint8_t *gc_item(const GCMemory *m, const GCBlock *b, uint64_t i) {
  return m->region + b->offset + gc_block_stride(b->format) * i;
}

// One-based dense index and the matching (or first vacant) slot.
typedef struct {
  uint32_t entry, slot;
} GCProbe;

static GCProbe gc_lookup(const GCMemory *m, const GCBlock *b, GCKey key) {
  uint64_t size = 2 * b->capacity;
  if (!size)
    return (GCProbe){0, 0};
  uint64_t slot = gc_hash(key) % size;
  for (;;) {
    uint32_t entry = gc_entry(m, b, slot);
    if (!entry)
      return (GCProbe){0, (uint32_t)slot};
    GCKey other = gc_key(m, b, gc_item(m, b, entry - 1));
    if (gc_same_key(key, other))
      return (GCProbe){entry, (uint32_t)slot};
    slot = (slot + 1) % size;
  }
}

static GCProbe gc_probe(const GCMemory *m, const GCBlock *b, const uint8_t *row) {
  GCKey key = gc_key(m, b, row);
  return gc_lookup(m, b, key);
}

static void gc_reindex(GCMemory *m, const GCBlock *b) {
  if (!gc_keys(b->format))
    return;
  memset(gc_bucket(m, b, 0), 0, b->capacity * 2 * sizeof(uint32_t));
  for (uint32_t i = 0; i < b->count; ++i) {
    GCProbe p = gc_probe(m, b, gc_item(m, b, i));
    gc_index(m, b, p.slot, i + 1);
  }
}

static void gc_remove(GCMemory *m, GCBlock *b, uint64_t slot, uint32_t entry) {
  // Fill the dense hole with the last element, then close the probe cluster.
  if (entry < b->count) {
    uint8_t *last = gc_item(m, b, b->count - 1);
    GCProbe old = gc_probe(m, b, last);
    memcpy(gc_item(m, b, entry - 1), last, gc_stride(b->format));
    gc_index(m, b, old.slot, entry);
  }
  --b->count;
  uint64_t size = b->capacity * 2;
  for (uint64_t i = (slot + 1) % size;; i = (i + 1) % size) {
    uint32_t candidate = gc_entry(m, b, i);
    if (!candidate)
      break;
    GCKey key = gc_key(m, b, gc_item(m, b, candidate - 1));
    uint64_t home = gc_hash(key) % size;
    if ((slot + size - home) % size < (i + size - home) % size) {
      gc_index(m, b, slot, candidate);
      slot = i;
    }
  }
  gc_index(m, b, slot, 0);
}

static int gc_resize(GCMemory *m, GCBlock *b, uint64_t index, uint64_t minimum, int exact,
                     int promote, int write) {
  uint64_t oldCapacity = gc_capacity(b);
  int input = !!(b->format & GC_INPUT_ASCII);
  if (minimum <= oldCapacity && !promote && !(input && write))
    return 0;
  uint64_t format = promote ? gc_plain_format(b->format) : b->format & ~GC_INPUT_ASCII;
  uint64_t oldSize = gc_block_size(b);
  uint64_t cost = gc_block_cost(format);
  uint64_t maximum = (m->budget - graphc_used(m) + oldSize) / cost;
  if (minimum > maximum || oldCapacity > maximum)
    return GC_ALLOCATION;
  uint64_t capacity = minimum > oldCapacity ? minimum : oldCapacity;
  if (!exact && capacity > oldCapacity) {
    // Double when possible. Near the ceiling use half of the headroom.
    uint64_t extra = maximum - oldCapacity;
    uint64_t growth = oldCapacity <= extra ? oldCapacity : (extra + 1) / 2;
    if (capacity < oldCapacity + growth)
      capacity = oldCapacity + growth;
  }
  uint64_t delta = capacity * cost - oldSize;
  uint64_t end = b->offset + oldSize;
  if (delta && end < m->payload)
    memmove(m->region + end + delta, m->region + end, m->payload - end);
  for (uint64_t j = index + 1; delta && j < m->live; ++j) {
    GCBlock next;
    gc_load(m, j, &next);
    next.offset += delta;
    gc_save(m, j, &next);
  }
  uint8_t *bytes = m->region + b->offset;
  if (input && b->count)
    memcpy(bytes, m->input + b->capacity, b->count);
  if (promote) {
    for (uint64_t i = b->count; i; --i) {
      uint32_t point = bytes[i - 1];
      memcpy(bytes + 4 * (i - 1), &point, sizeof point);
    }
  }
  b->format = format;
  b->capacity = capacity;
  m->payload += delta;
  gc_reindex(m, b);
  gc_save(m, index, b);
  gc_account(m);
  return 0;
}

static int gc_grow(GCMemory *m, GCBlock *b, uint64_t index, uint64_t minimum, int exact) {
  return gc_resize(m, b, index, minimum, exact, 0, 0);
}

static int gc_valid_scalar(uint64_t c) {
  return c <= 0x10ffff && !(c >= 0xd800 && c <= 0xdfff);
}

static uint64_t gc_read_be(const uint8_t *p, unsigned width) {
  uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i)
    value = (value << 8) | p[i];
  return value;
}

static void gc_write_be(uint8_t *p, uint64_t value, unsigned width) {
  for (unsigned i = width; i; --i) {
    p[i - 1] = (uint8_t)value;
    value >>= 8;
  }
}

static int gc_import(GCMemory *m, uint64_t format, const uint8_t *data, uint64_t size,
                     uint64_t *ticket, unsigned depth) {
  if (!gc_valid_format(format) || depth > GC_MAX_DEPTH)
    return GC_INVALID_OWNER;
  uint64_t stride = gc_stride(format);
  if (gc_nested(format)) {
    if (size < 16)
      return GC_INVALID_OWNER;
    uint64_t count = gc_read_be(data, 8), mask = gc_read_be(data + 8, 8);
    data += 16;
    size -= 16;
    uint64_t lanes = gc_lanes(format);
    if (count > size / stride || !mask || (lanes < 64 && mask >> lanes) ||
        (gc_kind(format) == GC_RECORD ? count != 1 : mask != gc_owners(format)))
      return GC_INVALID_OWNER;
    uint64_t index = m->live;
    int result = gc_alloc(m, format, count, ticket);
    if (result)
      return result;
    GCBlock b;
    gc_load(m, index, &b);
    b.owners = mask;
    // Imports append to the arena. No existing offset can change while a
    // descendant is being decoded.
    for (uint64_t i = 0; i < count; ++i) {
      uint8_t *row = gc_item(m, &b, i);
      for (uint64_t j = 0; j < lanes; ++j) {
        uint64_t word;
        if ((mask >> j) & 1) {
          if (size < 16)
            return GC_INVALID_OWNER;
          uint64_t child = gc_read_be(data, 8), bytes = gc_read_be(data + 8, 8);
          if (bytes > size - 16 ||
              (j == 0 && (format & GC_OWNS_KEY) && child != gc_format(GC_TEXT, 1, 0)))
            return GC_INVALID_OWNER;
          result = gc_import(m, child, data + 16, bytes, &word, depth + 1);
          if (result)
            return result;
          data += 16 + bytes;
          size -= 16 + bytes;
        } else {
          if (size < 8)
            return GC_INVALID_OWNER;
          word = gc_read_be(data, 8);
          data += 8;
          size -= 8;
        }
        memcpy(row + j * 8, &word, 8);
      }
      if (gc_keys(format)) {
        GCProbe p = gc_probe(m, &b, row);
        if (p.entry)
          return GC_INVALID_OWNER;
        gc_index(m, &b, p.slot, (uint32_t)(i + 1));
      }
    }
    if (size)
      return GC_INVALID_OWNER;
    b.count = count;
    gc_save(m, index, &b);
    return 0;
  }
  if (size % stride)
    return GC_INVALID_OWNER;
  uint64_t count = size / stride;
  int result = gc_alloc(m, format, count, ticket);
  if (result)
    return result;
  GCBlock b;
  gc_load(m, m->live - 1, &b);
  uint8_t *out = m->region + b.offset;
  if (gc_kind(format) == GC_BYTES) {
    if (size)
      memcpy(out, data, size);
  } else if (gc_kind(format) == GC_TEXT) {
    for (uint64_t i = 0; i < size; i += 4) {
      uint32_t c = (uint32_t)gc_read_be(data + i, 4);
      if (!gc_valid_scalar(c)) {
        result = GC_UNICODE;
        break;
      }
      memcpy(out + i, &c, 4);
    }
  } else {
    for (uint64_t i = 0; i < size; i += 8) {
      uint64_t word = gc_read_be(data + i, 8);
      memcpy(out + i, &word, 8);
    }
    if (gc_keys(format))
      for (uint32_t i = 0; i < count; ++i) {
        GCProbe p = gc_probe(m, &b, gc_item(m, &b, i));
        if (p.entry) {
          result = GC_INVALID_OWNER;
          break;
        }
        gc_index(m, &b, p.slot, i + 1);
      }
  }
  if (result) {
    graphc_release(m, b.ticket);
    *ticket = 0;
    return result;
  }
  b.count = count;
  gc_save(m, m->live - 1, &b);
  return 0;
}

int graphc_import(GCMemory *m, uint64_t format, const uint8_t *data, uint64_t size,
                  uint64_t *ticket) {
  if (!m || !ticket || (!data && size))
    return GC_INVALID_OWNER;
  uint64_t live = m->live, payload = m->payload;
  int result = gc_import(m, format, data, size, ticket, 0);
  if (result) {
    // All new allocations form a suffix, even for an incomplete tree.
    m->live = live;
    m->payload = payload;
    *ticket = 0;
  }
  return result;
}

static int gc_export(const GCMemory *m, uint64_t format, uint64_t ticket, uint8_t *data,
                     uint64_t capacity, uint64_t *size, unsigned depth) {
  uint64_t index;
  GCBlock b;
  if (!size || depth > GC_MAX_DEPTH || !gc_find(m, ticket, &b, &index) ||
      gc_plain_format(b.format) != format)
    return GC_INVALID_OWNER;
  if (b.owners) {
    if (!data || capacity < 16)
      return GC_OUTPUT_LIMIT;
    gc_write_be(data, b.count, 8);
    gc_write_be(data + 8, b.owners, 8);
    uint64_t n = 16;
    for (uint64_t i = 0; i < b.count; ++i) {
      const uint8_t *row = gc_item(m, &b, i);
      for (uint64_t j = 0; j < gc_lanes(format); ++j) {
        uint64_t word = gc_word(row + 8 * j);
        if ((b.owners >> j) & 1) {
          if (capacity - n < 16)
            return GC_OUTPUT_LIMIT;
          GCBlock child;
          uint64_t bytes;
          if (!gc_find(m, word, &child, &index))
            return GC_INVALID_OWNER;
          int result = gc_export(m, gc_plain_format(child.format), word, data + n + 16,
                                 capacity - n - 16, &bytes, depth + 1);
          if (result)
            return result;
          gc_write_be(data + n, gc_plain_format(child.format), 8);
          gc_write_be(data + n + 8, bytes, 8);
          n += 16 + bytes;
        } else {
          if (capacity - n < 8)
            return GC_OUTPUT_LIMIT;
          gc_write_be(data + n, word, 8);
          n += 8;
        }
      }
    }
    *size = n;
    return 0;
  }
  *size = gc_stride(format) * b.count;
  if (*size > capacity || (!data && *size))
    return GC_OUTPUT_LIMIT;
  const uint8_t *in = gc_read_items(m, &b, 0);
  if (gc_kind(format) == GC_BYTES) {
    if (*size)
      memcpy(data, in, *size);
  } else if (gc_kind(format) == GC_TEXT) {
    uint64_t stride = gc_block_stride(b.format);
    for (uint64_t i = 0; i < b.count; ++i)
      gc_write_be(data + 4 * i, gc_scalar(in + i * stride, stride), 4);
  } else {
    for (uint64_t i = 0; i < *size; i += 8) {
      uint64_t word;
      memcpy(&word, in + i, 8);
      gc_write_be(data + i, word, 8);
    }
  }
  return 0;
}

int graphc_export(const GCMemory *m, uint64_t format, uint64_t ticket, uint8_t *data,
                  uint64_t capacity, uint64_t *size) {
  return gc_export(m, format, ticket, data, capacity, size, 0);
}

// Descriptor = ticket, start, count. The compiler reserves UINT64_MAX for
// the immutable input ticket and for the whole-owner count sentinel.
static int gc_view(const GCMemory *m, uint64_t format, const uint64_t *d, GCView *view) {
  uint64_t length;
  view->whole = d[2] == UINT64_MAX;
  view->input = d[0] == UINT64_MAX;
  if (view->input) {
    if (format != gc_format(GC_BYTES, 1, 0) || view->whole)
      return GC_INVALID_OWNER;
    length = m->length;
  } else {
    if (!gc_find(m, d[0], &view->block, &view->index))
      return GC_INVALID_OWNER;
    if (gc_plain_format(view->block.format) != format) {
      // A dense map entry can lend a single immutable record, without
      // allocating a second record descriptor or exposing either ticket.
      if (gc_kind(format) != GC_RECORD || gc_kind(view->block.format) != GC_MAP ||
          gc_lanes(format) != gc_lanes(view->block.format) || !view->block.owners ||
          d[2] != 1)
        return GC_INVALID_OWNER;
    }
    length = view->block.count;
  }
  view->start = d[1];
  view->count = view->whole ? length : d[2];
  if (view->start > length || view->count > length - view->start)
    return GC_BOUNDS;
  if (gc_keys(format) && (view->start || view->count != length))
    return GC_INVALID_OWNER;
  return 0;
}

static int gc_matches(const GCMemory *m, const GCLayout *layout, const uint64_t *descriptor,
                      unsigned depth) {
  GCView v;
  if (!layout || depth > GC_MAX_DEPTH || gc_view(m, layout->format, descriptor, &v) ||
      v.input || v.block.owners != layout->owners)
    return 0;
  if (!layout->owners)
    return 1;
  for (uint64_t i = 0; i < v.count; ++i) {
    const uint8_t *row = gc_item(m, &v.block, v.start + i);
    unsigned child = 0;
    for (uint64_t j = 0; j < gc_lanes(layout->format); ++j) {
      if (!((layout->owners >> j) & 1))
        continue;
      uint64_t part[] = {gc_word(row + j * 8), 0, UINT64_MAX};
      if (!gc_matches(m, layout->children[child++], part, depth + 1))
        return 0;
    }
  }
  return 1;
}

int graphc_matches(const GCMemory *m, const GCLayout *layout, uint64_t ticket, uint64_t start,
                   uint64_t count) {
  const uint64_t descriptor[] = {ticket, start, count};
  return m && gc_matches(m, layout, descriptor, 0);
}

// A valid arena is a forest. Two rooted subtrees overlap precisely when
// one root is reachable from the other. Fail closed on malformed edges.
static int gc_reaches(const GCMemory *m, uint64_t root, uint64_t other, unsigned depth) {
  GCBlock b;
  uint64_t index;
  if (root == other || depth > GC_MAX_DEPTH || !gc_find(m, root, &b, &index))
    return 1;
  if (b.owners)
    for (uint64_t i = 0; i < b.count; ++i) {
      const uint8_t *row = gc_item(m, &b, i);
      for (uint64_t j = 0; j < gc_lanes(b.format); ++j)
        if (((b.owners >> j) & 1) && gc_reaches(m, gc_word(row + j * 8), other, depth + 1))
          return 1;
    }
  return 0;
}

int graphc_related(const GCMemory *m, uint64_t first, uint64_t second) {
  return !m || gc_reaches(m, first, second, 0) || gc_reaches(m, second, first, 0);
}

static const uint8_t *gc_data(const GCMemory *m, const GCView *view) {
  if (view->input)
    return view->start ? m->input + view->start : m->input;
  return gc_read_items(m, &view->block, view->start);
}

static uint64_t gc_lane(const uint8_t *data, uint64_t format, uint64_t lane) {
  if (gc_kind(format) == GC_BYTES)
    return *data;
  if (gc_kind(format) == GC_TEXT)
    return gc_scalar(data, gc_block_stride(format));
  uint64_t word;
  memcpy(&word, data + lane * 8, 8);
  return word;
}

static uint64_t gc_order(uint64_t x, uint64_t order) {
  uint64_t sign = UINT64_C(1) << 63;
  switch (order) {
  case GC_SIGNED:
    return x ^ sign;
  case GC_FLOAT32:
    return x & UINT32_C(0x80000000) ? (uint32_t)~x : x ^ UINT32_C(0x80000000);
  case GC_FLOAT64:
    return x & sign ? ~x : x ^ sign;
  default:
    return x;
  }
}

static uint64_t gc_record_key(const GCMemory *m, const uint8_t *item, uint64_t lane) {
  GCBlock record;
  uint64_t index;
  if (!gc_find(m, gc_word(item), &record, &index) || gc_kind(record.format) != GC_RECORD ||
      lane >= gc_lanes(record.format))
    return 0;
  return gc_lane(gc_item(m, &record, 0), record.format, lane);
}

static int gc_less(const GCMemory *m, const GCBlock *b, uint64_t i, uint64_t j, uint64_t lane,
                   uint64_t order) {
  const uint8_t *left = gc_item(m, b, i), *right = gc_item(m, b, j);
  uint64_t a, other;
  if (order & GC_BOXED) {
    a = gc_record_key(m, left, lane);
    other = gc_record_key(m, right, lane);
  } else {
    a = gc_lane(left, b->format, lane);
    other = gc_lane(right, b->format, lane);
  }
  order &= ~GC_BOXED;
  if (order != GC_LEXICAL)
    return gc_order(a, order) < gc_order(other, order);
  GCKey x = gc_string_key(m, a), y = gc_string_key(m, other);
  if (!x.data || !y.data)
    return 0;
  for (uint64_t k = 0; k < x.size && k < y.size; ++k) {
    uint32_t first = gc_scalar(x.data + k * x.stride, x.stride);
    uint32_t second = gc_scalar(y.data + k * y.stride, y.stride);
    if (first != second)
      return first < second;
  }
  return x.size < y.size;
}

static void gc_swap(GCMemory *m, const GCBlock *b, uint64_t i, uint64_t j,
                    uint64_t *scratch) {
  uint8_t *a = gc_item(m, b, i), *other = gc_item(m, b, j);
  uint64_t stride = gc_block_stride(b->format);
  memcpy(scratch, a, stride);
  memcpy(a, other, stride);
  memcpy(other, scratch, stride);
}

static void gc_sift(GCMemory *m, const GCBlock *b, uint64_t root, uint64_t count,
                    uint64_t lane, uint64_t order, uint64_t *scratch) {
  while (root < count / 2) {
    uint64_t child = 2 * root + 1;
    if (child + 1 < count && gc_less(m, b, child, child + 1, lane, order))
      ++child;
    if (!gc_less(m, b, root, child, lane, order))
      break;
    gc_swap(m, b, root, child, scratch);
    root = child;
  }
}

// Iterative heapsort uses constant scratch and a worst-case O(n log n) bound.
static void gc_sort(GCMemory *m, const GCBlock *b, uint64_t lane, uint64_t order,
                    uint64_t *scratch) {
  for (uint64_t i = b->count / 2; i; --i)
    gc_sift(m, b, i - 1, b->count, lane, order, scratch);
  for (uint64_t n = b->count; n > 1; --n) {
    gc_swap(m, b, 0, n - 1, scratch);
    gc_sift(m, b, 0, n - 1, lane, order, scratch);
  }
  gc_reindex(m, b);
}

// Strict UTF-8. Size once before allocating, so a failed conversion or
// reservation leaves both the source and all previous allocations intact.
static int gc_utf8(GCMemory *m, const uint8_t *input, uint64_t size, uint64_t *ticket,
                   int compact, int fromInput, uint64_t inputOffset) {
  if (compact) {
    uint64_t i = 0;
    for (; size - i >= 8; i += 8)
      if (gc_word(input + i) & UINT64_C(0x8080808080808080))
        break;
    for (; i < size && input[i] < 128; ++i)
      ;
    if (i == size) {
      uint64_t format = gc_format(GC_TEXT, 1, 0) | GC_ASCII;
      if (fromInput && size)
        format |= GC_INPUT_ASCII;
      int result = gc_alloc(m, format, size, ticket);
      if (result)
        return result;
      GCBlock text;
      gc_load(m, m->live - 1, &text);
      if (format & GC_INPUT_ASCII)
        text.capacity = inputOffset;
      else if (size)
        memcpy(m->region + text.offset, input, size);
      text.count = size;
      gc_save(m, m->live - 1, &text);
      return 0;
    }
  }
  uint8_t *out = NULL;
  GCBlock *text = &m->source.block;
  *ticket = 0;
  for (int pass = 0; pass <= 1; ++pass) {
    uint64_t count = 0;
    for (uint64_t i = 0; i < size;) {
      uint32_t first = input[i++], c = first;
      if (first >= 128) {
        if (first < 0xc2 || first > 0xf4)
          return GC_UNICODE;
        unsigned n = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        if (size - i < n)
          return GC_UNICODE;
        c &= 0x7f >> (n + 1);
        for (unsigned j = 0; j < n; ++j) {
          uint8_t b = input[i++];
          if ((b & 0xc0) != 0x80)
            return GC_UNICODE;
          c = (c << 6) | (b & 63);
        }
        if ((n == 2 && c < 0x800) || (n == 3 && c < 0x10000) || !gc_valid_scalar(c))
          return GC_UNICODE;
      }
      if (out)
        memcpy(out + 4 * count, &c, 4);
      ++count;
    }
    if (!pass) {
      int result = gc_alloc(m, gc_format(GC_TEXT, 1, 0), count, ticket);
      if (result)
        return result;
      gc_load(m, m->live - 1, text);
      text->count = count;
      out = m->region + text->offset;
    }
  }
  gc_save(m, m->live - 1, text);
  return 0;
}

static const uint8_t gc_base64_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                            "abcdefghijklmnopqrstuvwxyz"
                                            "0123456789+/";

enum { GC_B64_LENGTH = -1, GC_B64_DIGIT = -2, GC_B64_PADDING = -3, GC_B64_MEMORY = -4 };

#ifdef GC_BASE64_NEON
static uint8x16_t gc_neon_between(uint8x16_t value, uint8_t first, uint8_t last) {
  return vcleq_u8(vsubq_u8(value, vdupq_n_u8(first)), vdupq_n_u8(last - first));
}

static uint8x16_t gc_neon_encode(uint8x16_t value) {
  uint8x16_t result =
      vbslq_u8(vceqq_u8(value, vdupq_n_u8(62)), vdupq_n_u8('+'), vdupq_n_u8('/'));
  result = vbslq_u8(gc_neon_between(value, 52, 61), vsubq_u8(value, vdupq_n_u8(4)), result);
  result = vbslq_u8(gc_neon_between(value, 26, 51), vaddq_u8(value, vdupq_n_u8(71)), result);
  return vbslq_u8(vcleq_u8(value, vdupq_n_u8(25)), vaddq_u8(value, vdupq_n_u8('A')), result);
}

static uint8x16_t gc_neon_decode(uint8x16_t value) {
  uint8x16_t result =
      vbslq_u8(vceqq_u8(value, vdupq_n_u8('/')), vdupq_n_u8(63), vdupq_n_u8(128));
  result = vbslq_u8(vceqq_u8(value, vdupq_n_u8('+')), vdupq_n_u8(62), result);
  result = vbslq_u8(gc_neon_between(value, '0', '9'), vaddq_u8(value, vdupq_n_u8(4)), result);
  result =
      vbslq_u8(gc_neon_between(value, 'a', 'z'), vsubq_u8(value, vdupq_n_u8(71)), result);
  return vbslq_u8(gc_neon_between(value, 'A', 'Z'), vsubq_u8(value, vdupq_n_u8('A')), result);
}
#endif

#ifdef GC_BASE64_SSSE3
#define GC_AVX2 __attribute__((target("avx2")))
#define GC_VBMI __attribute__((target("avx512f,avx512bw,avx512vbmi")))

static int gc_has_avx2(void) {
#ifdef GRAPHC_BASE64_NO_AVX2
  return 0;
#else
  return __builtin_cpu_supports("avx2");
#endif
}
static int gc_has_vbmi(void) {
#if defined(GRAPHC_BASE64_NO_AVX512) || defined(GRAPHC_BASE64_NO_AVX2)
  return 0;
#else
  return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw") &&
         __builtin_cpu_supports("avx512vbmi");
#endif
}

// Each shuffled triple (b,a,c,b) gives two overlapping 16-bit windows.
// Mask and shift each sextet into its own byte using parallel multiplies.
static GC_AVX2 uint64_t gc_encode256(const uint8_t *p, uint8_t *out, uint64_t n) {
  const __m256i order = _mm256_broadcastsi128_si256(
      _mm_setr_epi8(1, 0, 2, 1, 4, 3, 5, 4, 7, 6, 8, 7, 10, 9, 11, 10));
  const __m256i offsets = _mm256_broadcastsi128_si256(
      _mm_setr_epi8(71, -4, -4, -4, -4, -4, -4, -4, -4, -4, -4, -19, -16, 65, 0, 0));
  uint64_t i = 0;
  // The second load reads four bytes ahead of the consumed block.
  for (; n - i >= 28; i += 24, out += 32) {
    __m256i x = _mm256_set_m128i(_mm_loadu_si128((const __m128i *)(p + i + 12)),
                                 _mm_loadu_si128((const __m128i *)(p + i)));
    x = _mm256_shuffle_epi8(x, order);
    __m256i s =
        _mm256_or_si256(_mm256_mulhi_epu16(_mm256_and_si256(x, _mm256_set1_epi32(0x0fc0fc00)),
                                           _mm256_set1_epi32(0x04000040)),
                        _mm256_mullo_epi16(_mm256_and_si256(x, _mm256_set1_epi32(0x003f03f0)),
                                           _mm256_set1_epi32(0x01000010)));
    __m256i index = _mm256_or_si256(
        _mm256_subs_epu8(s, _mm256_set1_epi8(51)),
        _mm256_and_si256(_mm256_cmpgt_epi8(_mm256_set1_epi8(26), s), _mm256_set1_epi8(13)));
    _mm256_storeu_si256((__m256i *)out,
                        _mm256_add_epi8(s, _mm256_shuffle_epi8(offsets, index)));
  }
  return i;
}

static GC_VBMI uint64_t gc_encode512(const uint8_t *p, uint8_t *out, uint64_t n) {
  static const uint8_t order[64] = {
      1,  0,  2,  1,  4,  3,  5,  4,  7,  6,  8,  7,  10, 9,  11, 10, 13, 12, 14, 13, 16, 15,
      17, 16, 19, 18, 20, 19, 22, 21, 23, 22, 25, 24, 26, 25, 28, 27, 29, 28, 31, 30, 32, 31,
      34, 33, 35, 34, 37, 36, 38, 37, 40, 39, 41, 40, 43, 42, 44, 43, 46, 45, 47, 46};
  uint64_t i = 0;
  for (; n - i >= 48; i += 48, out += 64) {
    __m512i x = _mm512_permutexvar_epi8(_mm512_loadu_si512(order),
                                        _mm512_maskz_loadu_epi8(0xffffffffffffULL, p + i));
    __m512i s =
        _mm512_or_si512(_mm512_mulhi_epu16(_mm512_and_si512(x, _mm512_set1_epi32(0x0fc0fc00)),
                                           _mm512_set1_epi32(0x04000040)),
                        _mm512_mullo_epi16(_mm512_and_si512(x, _mm512_set1_epi32(0x003f03f0)),
                                           _mm512_set1_epi32(0x01000010)));
    _mm512_storeu_si512(out,
                        _mm512_permutexvar_epi8(s, _mm512_loadu_si512(gc_base64_alphabet)));
  }
  return i;
}
#endif

static void gc_base64_encode(const uint8_t *input, uint64_t size, uint8_t *out) {
#ifdef GC_BASE64_NEON
  while (size >= 48) {
    uint8x16x3_t raw = vld3q_u8(input);
    uint8x16_t a = raw.val[0], b = raw.val[1], c = raw.val[2];
    uint8x16_t mask = vdupq_n_u8(63);
    uint8x16x4_t digits = {{
        gc_neon_encode(vshrq_n_u8(a, 2)),
        gc_neon_encode(vandq_u8(vorrq_u8(vshlq_n_u8(a, 4), vshrq_n_u8(b, 4)), mask)),
        gc_neon_encode(vandq_u8(vorrq_u8(vshlq_n_u8(b, 2), vshrq_n_u8(c, 6)), mask)),
        gc_neon_encode(vandq_u8(c, mask)),
    }};
    vst4q_u8(out, digits);
    input += 48;
    out += 64;
    size -= 48;
  }
#elif defined(GC_BASE64_SSSE3)
  if (size >= 28 && gc_has_avx2()) {
    uint64_t done = size >= 48 && gc_has_vbmi() ? gc_encode512(input, out, size)
                                                : gc_encode256(input, out, size);
    input += done;
    out += done / 3 * 4;
    size -= done;
  }
#endif
  while (size >= 3) {
    out[0] = gc_base64_alphabet[input[0] >> 2];
    out[1] = gc_base64_alphabet[((input[0] & 3) << 4) | (input[1] >> 4)];
    out[2] = gc_base64_alphabet[((input[1] & 15) << 2) | (input[2] >> 6)];
    out[3] = gc_base64_alphabet[input[2] & 63];
    input += 3;
    out += 4;
    size -= 3;
  }
  if (size) {
    uint8_t second = size == 2 ? input[1] : 0;
    out[0] = gc_base64_alphabet[input[0] >> 2];
    out[1] = gc_base64_alphabet[((input[0] & 3) << 4) | (second >> 4)];
    out[2] = size == 2 ? gc_base64_alphabet[(second & 15) << 2] : '=';
    out[3] = '=';
  }
}

// Zero denotes an invalid byte. The offset leaves the whole table in .rodata
// and lets byte input use one indexed load. Wide text must check before indexing.
static const uint8_t gc_base64_values[256] = {
    ['A'] = 1,  ['B'] = 2,  ['C'] = 3,  ['D'] = 4,  ['E'] = 5,  ['F'] = 6,  ['G'] = 7,
    ['H'] = 8,  ['I'] = 9,  ['J'] = 10, ['K'] = 11, ['L'] = 12, ['M'] = 13, ['N'] = 14,
    ['O'] = 15, ['P'] = 16, ['Q'] = 17, ['R'] = 18, ['S'] = 19, ['T'] = 20, ['U'] = 21,
    ['V'] = 22, ['W'] = 23, ['X'] = 24, ['Y'] = 25, ['Z'] = 26, ['a'] = 27, ['b'] = 28,
    ['c'] = 29, ['d'] = 30, ['e'] = 31, ['f'] = 32, ['g'] = 33, ['h'] = 34, ['i'] = 35,
    ['j'] = 36, ['k'] = 37, ['l'] = 38, ['m'] = 39, ['n'] = 40, ['o'] = 41, ['p'] = 42,
    ['q'] = 43, ['r'] = 44, ['s'] = 45, ['t'] = 46, ['u'] = 47, ['v'] = 48, ['w'] = 49,
    ['x'] = 50, ['y'] = 51, ['z'] = 52, ['0'] = 53, ['1'] = 54, ['2'] = 55, ['3'] = 56,
    ['4'] = 57, ['5'] = 58, ['6'] = 59, ['7'] = 60, ['8'] = 61, ['9'] = 62, ['+'] = 63,
    ['/'] = 64,
};

#ifdef GC_BASE64_SSSE3
static GC_AVX2 __m256i gc_high_nibbles(__m256i x) {
  return _mm256_and_si256(_mm256_srli_epi16(x, 4), _mm256_set1_epi8(15));
}

// Bit k in low[l] admits the character with high nibble k+2 and low nibble l.
// On failure replay from the beginning of the batch to preserve error order.
static GC_AVX2 uint64_t gc_valid256(const uint8_t *p, uint64_t n) {
  const __m256i high = _mm256_broadcastsi128_si256(
      _mm_setr_epi8(0, 0, 1, 2, 4, 8, 16, 32, 0, 0, 0, 0, 0, 0, 0, 0));
  const __m256i low = _mm256_broadcastsi128_si256(
      _mm_setr_epi8(42, 62, 62, 62, 62, 62, 62, 62, 62, 62, 60, 21, 20, 20, 20, 21));
  uint64_t i = 0;
  while (n - i >= 32) {
    uint64_t batch = n - i >= 128 ? 128 : 32;
    __m256i bad = _mm256_setzero_si256();
    for (uint64_t j = 0; j < batch; j += 32) {
      __m256i x = _mm256_loadu_si256((const __m256i *)(p + i + j));
      __m256i bits = _mm256_and_si256(_mm256_shuffle_epi8(high, gc_high_nibbles(x)),
                                      _mm256_shuffle_epi8(low, x));
      bad = _mm256_or_si256(bad, _mm256_cmpeq_epi8(bits, _mm256_setzero_si256()));
    }
    if (_mm256_movemask_epi8(bad))
      break;
    i += batch;
  }
  return i;
}

static GC_AVX2 uint64_t gc_decode256(const uint8_t *p, uint8_t *out, uint64_t n) {
  const __m256i offsets = _mm256_broadcastsi128_si256(
      _mm_setr_epi8(0, 0, 19, 4, -65, -65, -71, -71, 0, 0, 0, 0, 0, 0, 0, 0));
  const __m256i order = _mm256_broadcastsi128_si256(
      _mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1, -1, -1));
  uint64_t i = 0;
  for (; n - i >= 24; i += 24, p += 32) {
    __m256i x = _mm256_loadu_si256((const __m256i *)p);
    __m256i s = _mm256_add_epi8(x, _mm256_shuffle_epi8(offsets, gc_high_nibbles(x)));
    s = _mm256_sub_epi8(s, _mm256_and_si256(_mm256_cmpeq_epi8(x, _mm256_set1_epi8('/')),
                                            _mm256_set1_epi8(3)));
    __m256i pairs = _mm256_maddubs_epi16(s, _mm256_set1_epi16(0x0140));
    __m256i triples = _mm256_madd_epi16(pairs, _mm256_set1_epi32(0x00011000));
    __m256i packed = _mm256_permutevar8x32_epi32(_mm256_shuffle_epi8(triples, order),
                                                 _mm256_setr_epi32(0, 1, 2, 4, 5, 6, 0, 0));
    _mm_storeu_si128((__m128i *)(out + i), _mm256_castsi256_si128(packed));
    _mm_storel_epi64((__m128i *)(out + i + 16), _mm256_extracti128_si256(packed, 1));
  }
  return i;
}

static GC_VBMI __m512i gc_lookup512(__m512i wire) {
  return _mm512_permutex2var_epi8(_mm512_loadu_si512(gc_base64_values), wire,
                                  _mm512_loadu_si512(gc_base64_values + 64));
}
static GC_VBMI uint64_t gc_valid512(const uint8_t *p, uint64_t n) {
  uint64_t i = 0;
  while (n - i >= 64) {
    uint64_t batch = n - i >= 256 ? 256 : 64;
    __mmask64 bad = 0;
    for (uint64_t j = 0; j < batch; j += 64) {
      __m512i x = _mm512_loadu_si512(p + i + j);
      // The permutation ignores bit 7. Reject non-ASCII explicitly.
      bad |= _mm512_movepi8_mask(x) |
             _mm512_cmpeq_epi8_mask(gc_lookup512(x), _mm512_setzero_si512());
    }
    if (bad)
      break;
    i += batch;
  }
  return i;
}
static GC_VBMI uint64_t gc_decode512(const uint8_t *p, uint8_t *out, uint64_t n,
                                     int validate) {
  static const uint8_t order[64] = {2,  1,  0,  6,  5,  4,  10, 9,  8,  14, 13, 12,
                                    18, 17, 16, 22, 21, 20, 26, 25, 24, 30, 29, 28,
                                    34, 33, 32, 38, 37, 36, 42, 41, 40, 46, 45, 44,
                                    50, 49, 48, 54, 53, 52, 58, 57, 56, 62, 61, 60};
  uint64_t i = 0;
  for (; n - i >= 48; i += 48, p += 64) {
    __m512i x = _mm512_loadu_si512(p);
    __m512i digits = gc_lookup512(x);
    if (validate &&
        (_mm512_movepi8_mask(x) | _mm512_cmpeq_epi8_mask(digits, _mm512_setzero_si512())))
      break;
    __m512i s = _mm512_sub_epi8(digits, _mm512_set1_epi8(1));
    __m512i pairs = _mm512_maddubs_epi16(s, _mm512_set1_epi16(0x0140));
    __m512i triples = _mm512_madd_epi16(pairs, _mm512_set1_epi32(0x00011000));
    _mm512_mask_storeu_epi8(out + i, 0xffffffffffffULL,
                            _mm512_permutexvar_epi8(_mm512_loadu_si512(order), triples));
  }
  return i;
}
#endif

static int gc_base64_digit(uint32_t c) {
  return c < sizeof gc_base64_values ? (int)gc_base64_values[c] - 1 : -1;
}

#ifdef GC_BASE64_SSSE3
#define GC_SSSE3 __attribute__((target("ssse3")))

static int gc_base64_has_ssse3(void) { return __builtin_cpu_supports("ssse3"); }

static GC_SSSE3 __m128i gc_ssse3_between(__m128i value, char first, char last) {
  return _mm_and_si128(_mm_cmpgt_epi8(value, _mm_set1_epi8(first - 1)),
                       _mm_cmpgt_epi8(_mm_set1_epi8(last + 1), value));
}

static GC_SSSE3 __m128i gc_ssse3_digits(__m128i wire, __m128i *valid) {
  // Signed byte comparisons also reject high bytes because every lower bound
  // is positive. The character classes are disjoint.
  __m128i upper = gc_ssse3_between(wire, 'A', 'Z');
  __m128i lower = gc_ssse3_between(wire, 'a', 'z');
  __m128i digit = gc_ssse3_between(wire, '0', '9');
  __m128i plus = _mm_cmpeq_epi8(wire, _mm_set1_epi8('+'));
  __m128i slash = _mm_cmpeq_epi8(wire, _mm_set1_epi8('/'));
  *valid = _mm_or_si128(_mm_or_si128(upper, lower),
                        _mm_or_si128(digit, _mm_or_si128(plus, slash)));
  __m128i adjust = _mm_or_si128(_mm_and_si128(upper, _mm_set1_epi8(-'A')),
                                _mm_and_si128(lower, _mm_set1_epi8(26 - 'a')));
  adjust = _mm_or_si128(adjust, _mm_and_si128(digit, _mm_set1_epi8(52 - '0')));
  adjust = _mm_or_si128(adjust, _mm_and_si128(plus, _mm_set1_epi8(62 - '+')));
  adjust = _mm_or_si128(adjust, _mm_and_si128(slash, _mm_set1_epi8(63 - '/')));
  return _mm_add_epi8(wire, adjust);
}

static GC_SSSE3 uint64_t gc_ssse3_valid_prefix(const uint8_t *input, uint64_t digits) {
  uint64_t i = 0;
  for (; digits - i >= 16; i += 16) {
    __m128i valid;
    gc_ssse3_digits(_mm_loadu_si128((const __m128i_u *)(input + i)), &valid);
    if (_mm_movemask_epi8(valid) != 0xffff)
      break;
  }
  return i;
}

static GC_SSSE3 uint64_t gc_ssse3_decode(const uint8_t *input, uint8_t *out, uint64_t size) {
  uint64_t written = 0;
  for (; size - written >= 12; written += 12, input += 16) {
    __m128i unused;
    __m128i digits = gc_ssse3_digits(_mm_loadu_si128((const __m128i_u *)input), &unused);
    // Combine adjacent sextets into twelve-bit words and then into twenty-four-
    // bit words. The shuffle extracts three bytes from each little-endian word.
    __m128i pairs = _mm_maddubs_epi16(digits, _mm_set1_epi16(0x0140));
    __m128i words = _mm_madd_epi16(pairs, _mm_set1_epi32(0x00011000));
    __m128i bytes = _mm_shuffle_epi8(
        words, _mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1, -1, -1));
    uint64_t low = (uint64_t)_mm_cvtsi128_si64(bytes);
    uint32_t high = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(bytes, 8));
    memcpy(out + written, &low, sizeof low);
    memcpy(out + written + sizeof low, &high, sizeof high);
  }
  return written;
}
#endif

static int gc_base64_size(const uint8_t *input, uint64_t size, uint64_t stride,
                          uint64_t *decoded) {
  if (size % 4)
    return GC_B64_LENGTH;
  *decoded = 0;
  if (!size)
    return 0;
  uint64_t padding = 0;
  if (gc_scalar(input + (size - 1) * stride, stride) == '=')
    padding = gc_scalar(input + (size - 2) * stride, stride) == '=' ? 2 : 1;
  uint64_t digits = size - padding;
  uint64_t i = 0;
#ifdef GC_BASE64_NEON
  for (; stride == 1 && digits - i >= 16; i += 16)
    if (vmaxvq_u8(gc_neon_decode(vld1q_u8(input + i))) >= 128)
      break;
#elif defined(GC_BASE64_SSSE3)
  if (stride == 1 && digits >= 64 && gc_has_vbmi())
    i = gc_valid512(input, digits);
  else if (stride == 1 && digits >= 32 && gc_has_avx2())
    i = gc_valid256(input, digits);
  else if (stride == 1 && digits >= 16 && gc_base64_has_ssse3())
    i = gc_ssse3_valid_prefix(input, digits);
#endif
  for (; i < digits; ++i) {
    uint32_t c = gc_scalar(input + i * stride, stride);
    if (c == '=')
      return GC_B64_PADDING;
    if (gc_base64_digit(c) < 0)
      return GC_B64_DIGIT;
  }
  if (padding && (gc_base64_digit(gc_scalar(input + (digits - 1) * stride, stride)) &
                  (padding == 1 ? 3 : 15)))
    return GC_B64_PADDING;
  *decoded = size / 4 * 3 - padding;
  return 0;
}

// Call only after validation. The exact extent identifies which lanes
// in the last quantum are real bytes.
static void gc_base64_decode(const uint8_t *input, uint64_t stride, uint8_t *out,
                             uint64_t size) {
#ifdef GC_BASE64_NEON
  while (stride == 1 && size >= 48) {
    uint8x16x4_t wire = vld4q_u8(input);
    uint8x16_t a = gc_neon_decode(wire.val[0]), b = gc_neon_decode(wire.val[1]);
    uint8x16_t c = gc_neon_decode(wire.val[2]), d = gc_neon_decode(wire.val[3]);
    uint8x16x3_t raw = {{
        vorrq_u8(vshlq_n_u8(a, 2), vshrq_n_u8(b, 4)),
        vorrq_u8(vshlq_n_u8(b, 4), vshrq_n_u8(c, 2)),
        vorrq_u8(vshlq_n_u8(c, 6), d),
    }};
    vst3q_u8(out, raw);
    input += 64;
    out += 48;
    size -= 48;
  }
#elif defined(GC_BASE64_SSSE3)
  if (stride == 1 && size >= 12 && gc_base64_has_ssse3()) {
    uint64_t written = size >= 48 && gc_has_vbmi()   ? gc_decode512(input, out, size, 0)
                       : size >= 24 && gc_has_avx2() ? gc_decode256(input, out, size)
                                                     : gc_ssse3_decode(input, out, size);
    input += written / 3 * 4;
    out += written;
    size -= written;
  }
#endif
  while (size >= 3) {
    unsigned a = (unsigned)gc_base64_digit(gc_scalar(input, stride));
    unsigned b = (unsigned)gc_base64_digit(gc_scalar(input + stride, stride));
    unsigned c = (unsigned)gc_base64_digit(gc_scalar(input + 2 * stride, stride));
    unsigned d = (unsigned)gc_base64_digit(gc_scalar(input + 3 * stride, stride));
    out[0] = (uint8_t)((a << 2) | (b >> 4));
    out[1] = (uint8_t)((b << 4) | (c >> 2));
    out[2] = (uint8_t)((c << 6) | d);
    input += 4 * stride;
    out += 3;
    size -= 3;
  }
  if (size) {
    unsigned a = (unsigned)gc_base64_digit(gc_scalar(input, stride));
    unsigned b = (unsigned)gc_base64_digit(gc_scalar(input + stride, stride));
    out[0] = (uint8_t)((a << 2) | (b >> 4));
    if (size == 2) {
      unsigned c = (unsigned)gc_base64_digit(gc_scalar(input + 2 * stride, stride));
      out[1] = (uint8_t)((b << 4) | (c >> 2));
    }
  }
}

// A Result frame stores the tag, success value, and error enumeration.
static void gc_base64_result(uint64_t *frame, int error, uint64_t count) {
  frame[0] = !error;
  frame[1] = error ? 0 : count;
  frame[2] = error ? (uint64_t)(-error - 1) : 0;
}

static int gc_base64(GCMemory *m, uint64_t command, GCView *view, uint64_t *frame) {
  int encode = command == GC_BASE64_ENCODE;
  int append = command == GC_BASE64_DECODE_INTO;
  uint64_t kind = gc_kind(frame[0]);
  uint64_t outputKind = encode ? frame[4] : GC_BYTES;
  if (((encode || append) && kind != GC_BYTES) || (kind != GC_TEXT && kind != GC_BYTES) ||
      (outputKind != GC_BYTES && outputKind != GC_TEXT))
    return GC_INVALID_OWNER;

  GCView *source = view;
  GCBlock *destination = &view->block;
  uint64_t sourceFormat = frame[0];
  if (append) {
    source = &m->source;
    sourceFormat = frame[4];
    if (!view->whole || frame[1] == frame[5] ||
        (sourceFormat != gc_format(GC_TEXT, 1, 0) &&
         sourceFormat != gc_format(GC_BYTES, 1, 0)))
      return GC_INVALID_OWNER;
    int result = gc_view(m, sourceFormat, frame + 5, source);
    if (result)
      return result;
  }

  uint64_t size = source->count, count = 0, staged = 0;
  uint64_t stride = source->input ? 1 : gc_block_stride(source->block.format);
  if (encode) {
    // Dividing before rounding up bounds the arithmetic even if the
    // maximum supported buffer size increases.
    uint64_t quanta = size / 3 + (size % 3 != 0);
    if (quanta > UINT64_MAX / 4)
      return GC_ALLOCATION;
    count = quanta * 4;
  } else {
    const uint8_t *wire = gc_data(m, source);
    uint64_t consumed = 0;
#if defined(GRAPHC_STANDALONE_OUTPUT) && defined(GC_BASE64_SSSE3)
    // Only the standalone host owns disjoint immutable input and private arena.
    // Stage into unused payload without publishing a ticket or touching staged
    // output. Leave the last quantum for canonical padding checks. Non-append
    // decode reports one assertion for all malformed input.
    if (!append && source->input && m == gc_output_memory && !gc_deferred.data &&
        size >= 68 && size % 4 == 0 && gc_has_vbmi()) {
      uint64_t blocks = (size - 4) / 64;
      if (blocks * 48 + sizeof(GCBlock) <= m->budget - graphc_used(m)) {
        staged = gc_decode512(wire, m->region + m->payload, blocks * 48, 1);
        if (staged != blocks * 48)
          return GC_ASSERTION;
        consumed = blocks * 64;
      }
    }
#endif
    int result =
        gc_base64_size(consumed ? wire + consumed : wire, size - consumed, stride, &count);
    count += staged;
    if (result) {
      if (!append)
        return GC_ASSERTION;
      gc_base64_result(frame, result, 0);
      return 0;
    }
  }

  uint64_t index;
  if (append) {
    index = view->index;
    if (count > UINT64_MAX - destination->count ||
        gc_grow(m, destination, index, destination->count + count, 1)) {
      gc_base64_result(frame, GC_B64_MEMORY, 0);
      return 0;
    }
    // A previous arena block's growth can have shifted the source payload.
    int result = gc_view(m, sourceFormat, frame + 5, source);
    if (result)
      return result;
  } else {
    uint64_t format = gc_format(outputKind, 1, 0);
    if (outputKind == GC_TEXT)
      format |= GC_ASCII;
    int result = gc_alloc(m, format, count, frame);
    if (result)
      return result;
    index = m->live - 1;
    destination = &m->source.block;
    gc_load(m, index, destination);
  }

  uint8_t *output = gc_item(m, destination, destination->count);
  if (encode)
    gc_base64_encode(gc_data(m, source), size, output);
  else if (count)
    gc_base64_decode(gc_data(m, source) + staged / 3 * 4, stride, output + staged, count - staged);
  destination->count += count;
  gc_save(m, index, destination);
  if (append)
    gc_base64_result(frame, 0, count);
  return 0;
}

static void gc_stage_bytes(GCMemory *m, uint64_t start, const uint8_t *data, uint64_t size) {
  if (!size)
    return;
#ifdef GRAPHC_STANDALONE_OUTPUT
  if (m == gc_output_memory) {
    gc_deferred.data = data;
    gc_deferred.start = start;
    gc_deferred.size = size;
    return;
  }
#endif
  memcpy(m->sink + start, data, size);
}

static int gc_emit(GCMemory *m, const GCView *v, uint64_t kind, uint64_t *out) {
  if (!m->written || *m->written > m->capacity)
    return GC_INVALID_OWNER;
  uint64_t start = *m->written;
  const uint8_t *data = gc_data(m, v);
  if (kind == GC_BYTES) {
    if (v->count > m->capacity - start)
      return GC_OUTPUT_LIMIT;
    gc_stage_bytes(m, start, data, v->count);
    *out = v->count;
  } else if (kind == GC_TEXT && (v->block.format & GC_ASCII)) {
    uint64_t available = m->capacity - start;
    uint64_t count = v->count > available ? available : v->count;
    if (count != v->count) {
      if (count)
        memcpy(m->sink + start, data, count);
      return GC_OUTPUT_LIMIT;
    }
    gc_stage_bytes(m, start, data, count);
    *out = count;
  } else if (kind == GC_TEXT) {
    uint64_t cursor = start;
    for (uint64_t i = 0; i < v->count; ++i) {
      uint32_t c;
      memcpy(&c, data + 4 * i, 4);
      unsigned n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
      if (n > m->capacity - cursor)
        return GC_OUTPUT_LIMIT;
      for (unsigned j = n - 1; j; --j) {
        m->sink[cursor + j] = (uint8_t)(0x80 | (c & 63));
        c >>= 6;
      }
      m->sink[cursor] = (uint8_t)(c | (n == 1 ? 0 : n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0));
      cursor += n;
    }
    *out = cursor - start;
  } else {
    return GC_INVALID_OWNER;
  }
  *m->written += *out;
  return 0;
}

int graphc_copy_view(const GCMemory *m, uint64_t kind, const int64_t descriptor[3],
                     uint8_t *data, uint64_t capacity, uint64_t *size) {
  if (!m || !descriptor || !data || !size ||
      (kind != GC_TEXT && kind != GC_BYTES && kind != GC_VECTOR))
    return GC_INVALID_OWNER;
  uint64_t d[3];
  memcpy(d, descriptor, sizeof d);
  GCView v;
  int result = gc_view(m, gc_format(kind, 1, 0), d, &v);
  if (result)
    return result;
  if (kind == GC_VECTOR) {
    if (v.count > capacity / 8)
      return GC_CAPABILITY_LIMIT;
    const uint8_t *items = gc_data(m, &v);
    for (uint64_t i = 0; i < v.count; ++i)
      gc_write_be(data + 8 * i, gc_word(items + 8 * i), 8);
    *size = v.count * 8;
    return 0;
  }
  // Use the ordinary UTF-8 encoder without touching the execution sink.
  GCMemory writer = *m;
  uint64_t written = 0;
  writer.written = &written;
  writer.sink = data;
  writer.capacity = capacity;
  result = gc_emit(&writer, &v, kind, size);
  return result == GC_OUTPUT_LIMIT ? GC_CAPABILITY_LIMIT : result;
}

int graphc_own_buffer(GCMemory *m, uint64_t kind, const uint8_t *data, uint64_t size,
                      int64_t *slot) {
  if (!m || !slot || (!data && size) ||
      (kind != GC_TEXT && kind != GC_BYTES && kind != GC_VECTOR))
    return GC_INVALID_OWNER;
  uint64_t ticket = 0;
  int error = kind == GC_TEXT ? gc_utf8(m, data, size, &ticket, 0, 0, 0)
                              : graphc_import(m, gc_format(kind, 1, 0), data, size, &ticket);
  if (!error)
    memcpy(slot, &ticket, sizeof ticket);
  return error;
}

static int gc_child(const GCMemory *m, uint64_t ticket, uint64_t *frame) {
  GCBlock child;
  uint64_t slot;
  if (!gc_find(m, ticket, &child, &slot))
    return GC_INVALID_OWNER;
  frame[0] = ticket;
  frame[1] = 0;
  frame[2] = child.count;
  return 0;
}

static int gc_table(GCMemory *m, uint64_t command, GCView *v, uint64_t *frame) {
  GCBlock *b = &v->block;
  uint64_t format = b->format, keys = gc_keys(format);
  if (!keys)
    return GC_INVALID_OWNER;
  const uint8_t *key = (const uint8_t *)(frame + 4);
  GCProbe p;
  uint64_t arguments = keys;
  if ((format & GC_OWNS_KEY) && command != GC_INSERT) {
    GCView *text = &m->source;
    int error = gc_view(m, gc_format(GC_TEXT, 1, 0), frame + 4, text);
    if (error)
      return error;
    GCKey k = {gc_data(m, text), text->count, gc_block_stride(text->block.format)};
    p = gc_lookup(m, b, k);
    arguments = 3;
  } else {
    GCKey k = gc_key(m, b, key);
    if (!k.data)
      return GC_INVALID_OWNER;
    p = gc_lookup(m, b, k);
  }
  uint32_t entry = p.entry;
  switch (command) {
  case GC_CONTAINS:
    frame[0] = !!entry;
    return 0;
  case GC_GET:
  case GC_GET_OR: {
    if (gc_kind(format) != GC_MAP)
      return GC_INVALID_OWNER;
    if (!entry && command == GC_GET)
      return GC_MISSING_KEY;
    const uint8_t *value = entry ? gc_item(m, b, entry - 1) + keys * 8 : key + arguments * 8;
    if (format & GC_OWNS_ITEM)
      return entry ? gc_child(m, gc_word(value), frame) : GC_INVALID_OWNER;
    memmove(frame, value, (gc_lanes(format) - keys) * 8);
    return 0;
  }
  case GC_REMOVE:
    if (!v->whole)
      return GC_INVALID_OWNER;
    if (entry) {
      // The key was consumed by the lookup. Reuse its command frame
      // to retain the removed row until the hash index is consistent.
      if (b->owners)
        memcpy(frame, gc_item(m, b, entry - 1), gc_stride(format));
      gc_remove(m, b, p.slot, entry);
      gc_save(m, v->index, b);
      if (b->owners && gc_discard(m, (const uint8_t *)frame, b->owners))
        return GC_INVALID_OWNER;
    }
    frame[0] = !!entry;
    return 0;
  case GC_INSERT:
    if (!v->whole)
      return GC_INVALID_OWNER;
    if (!entry) {
      if (b->count == b->capacity) {
        int result = gc_grow(m, b, v->index, b->count + 1, 0);
        if (result) {
          if (b->owners && gc_discard(m, key, b->owners))
            return GC_INVALID_OWNER;
          return result;
        }
        p = gc_probe(m, b, key);
      }
      gc_index(m, b, p.slot, (uint32_t)(b->count + 1));
      ++b->count;
      gc_save(m, v->index, b);
    }
    uint8_t *out = gc_item(m, b, entry ? entry - 1 : b->count - 1);
    if (entry && b->owners) {
      if (gc_replace(m, out, key, b))
        return GC_INVALID_OWNER;
    } else
      memcpy(out, key, gc_stride(format));
    frame[0] = !entry;
    return 0;
  default:
    return GC_INVALID_OWNER;
  }
}

static int gc_store(GCMemory *m, uint64_t command, GCView *v, uint64_t *frame) {
  GCBlock *b = &v->block;
  uint64_t format = b->format, kind = gc_kind(format);
  if (gc_keys(format))
    return GC_INVALID_OWNER;
  int push = command != GC_PUT;
  uint64_t index = push ? b->count : frame[4];
  const uint64_t *item = frame + (push ? 4 : 5);
  if (!push && index >= b->count)
    return GC_BOUNDS;
  if (kind == GC_BYTES && *item > 255)
    return GC_BYTE_RANGE;
  if (kind == GC_TEXT && !gc_valid_scalar(*item))
    return GC_UNICODE;
  int promote = (format & GC_ASCII) && *item >= 128;
  if ((push && b->count == b->capacity) || promote || (format & GC_INPUT_ASCII)) {
    int result = gc_resize(m, b, v->index, b->count + push, !push, promote, 1);
    if (result) {
      if (b->owners && gc_discard(m, (const uint8_t *)item, b->owners))
        return GC_INVALID_OWNER;
      frame[0] = 0;
      return command == GC_TRY_PUSH ? 0 : result;
    }
  }
  uint8_t *dst = gc_item(m, b, index);
  if (!push && b->owners) {
    if (gc_replace(m, dst, item, b))
      return GC_INVALID_OWNER;
  } else if (kind == GC_BYTES || (b->format & GC_ASCII))
    *dst = (uint8_t)*item;
  else if (kind == GC_TEXT) {
    uint32_t point = (uint32_t)*item;
    memcpy(dst, &point, 4);
  } else
    memcpy(dst, item, gc_stride(format));
  if (push) {
    ++b->count;
    gc_save(m, v->index, b);
  }
  frame[0] = command == GC_TRY_PUSH ? 1 : b->count;
  return 0;
}

// A fixed scratch frame is reused by each native activation. Ordinary
// operations receive format, descriptor (3 words), then inline arguments.
// The result replaces the front of the frame only after arguments are read.
int graphc_dispatch(GCMemory *m, uint64_t command, uint64_t frame[GC_FRAME_WORDS]) {
  if (!m || !frame)
    return GC_INVALID_OWNER;
  // DROP has its own barrier in gc_sweep and can retire a terminal buffer
  // without touching its bytes. Other commands may mutate or stage a new span.
  if (command != GC_DROP)
    gc_flush_deferred(m);
  switch (command) {
  case GC_LIMIT:
    frame[0] = m->budget;
    return 0;
  case GC_USED:
    frame[0] = graphc_used(m);
    return 0;
  case GC_PEAK:
    frame[0] = m->peak;
    return 0;
  case GC_RECORD_INIT:
  case GC_TRY_RECORD: {
    uint64_t format = frame[0], mask = frame[1], lanes = gc_lanes(format);
    if (!gc_valid_format(format) || gc_kind(format) != GC_RECORD || !mask ||
        (lanes < 64 && mask >> lanes))
      return GC_INVALID_OWNER;
    int result = gc_alloc(m, format, 1, &frame[0]);
    if (result) {
      if (gc_discard(m, (const uint8_t *)(frame + 2), mask))
        return GC_INVALID_OWNER;
      return command == GC_TRY_RECORD && result == GC_ALLOCATION ? 0 : result;
    }
    GCBlock *b = &m->target.block;
    gc_load(m, m->live - 1, b);
    b->count = 1;
    b->owners = mask;
    memcpy(gc_item(m, b, 0), frame + 2, lanes * 8);
    gc_save(m, m->live - 1, b);
    return 0;
  }
  case GC_ALLOC:
  case GC_TRY_ALLOC: {
    uint64_t format = frame[0];
    if (!gc_valid_format(format) || gc_kind(format) == GC_RECORD)
      return GC_INVALID_OWNER;
    if (gc_kind(format) == GC_TEXT)
      format |= GC_ASCII;
    int result = gc_alloc(m, format, frame[1], &frame[0]);
    return command == GC_TRY_ALLOC && result == GC_ALLOCATION ? 0 : result;
  }
  default:
    break;
  }
  uint64_t format = frame[0], kind = gc_kind(format);
  if (!gc_valid_format(format))
    return GC_INVALID_OWNER;
  GCView *view = &m->target;
  int result = gc_view(m, format, frame + 1, view);
  if (result)
    return result;
  GCBlock *b = &view->block;
  if (kind == GC_RECORD && command != GC_FIELD && command != GC_PUT_FIELD &&
      command != GC_BORROW && command != GC_LENGTH && command != GC_DROP)
    return GC_INVALID_OWNER;
  switch (command) {
  case GC_FIELD:
  case GC_PUT_FIELD: {
    uint64_t offset = frame[4], width = frame[5];
    if (kind != GC_RECORD || view->count != 1 || offset >= gc_lanes(format) ||
        width > gc_lanes(format) - offset)
      return GC_INVALID_OWNER;
    uint64_t mask = b->owners >> offset;
    if (width ? (width == 64 ? mask : mask & ((UINT64_C(1) << width) - 1)) != 0 : !(mask & 1))
      return GC_INVALID_OWNER;
    uint8_t *field = gc_item(m, b, view->start) + offset * 8;
    if (command == GC_FIELD) {
      if (!width)
        return gc_child(m, gc_word(field), frame);
      memcpy(frame, field, width * 8);
      return 0;
    }
    if (!view->whole || b->format != format)
      return GC_INVALID_OWNER;
    uint64_t old = width ? 0 : gc_word(field);
    memcpy(field, frame + 6, (width ? width : 1) * 8);
    frame[0] = 0;
    return width ? 0 : graphc_release(m, old);
  }
  case GC_LENGTH:
    frame[0] = view->count;
    return 0;
  case GC_CAPACITY:
    frame[0] = view->whole ? gc_capacity(b) : view->count;
    return 0;
  case GC_BORROW:
  case GC_SLICE: {
    uint64_t start = command == GC_SLICE ? frame[4] : 0;
    uint64_t count = command == GC_SLICE ? frame[5] : view->count;
    if (command == GC_SLICE && gc_keys(format))
      return GC_INVALID_OWNER;
    if (start > view->count || count > view->count - start)
      return GC_BOUNDS;
    frame[0] = frame[1];
    frame[1] = view->start + start;
    frame[2] = count;
    return 0;
  }
  case GC_AT: {
    if (frame[4] >= view->count)
      return GC_BOUNDS;
    uint64_t physical = view->input ? format : b->format;
    const uint8_t *data = gc_data(m, view) + frame[4] * gc_block_stride(physical);
    if (gc_nested(format)) {
      if (kind != GC_MAP)
        return gc_child(m, gc_word(data), frame);
      frame[0] = b->ticket;
      frame[1] = view->start + frame[4];
      frame[2] = 1;
    } else if (kind == GC_TEXT || kind == GC_BYTES)
      frame[0] = gc_lane(data, physical, 0);
    else
      memcpy(frame, data, gc_stride(format));
    return 0;
  }
  case GC_UTF8:
  case GC_TRY_UTF8:
    if (kind != GC_BYTES)
      return GC_INVALID_OWNER;
    result = gc_utf8(m, gc_data(m, view), view->count, frame, 1,
                     view->input && m->input_stable, view->start);
    return command == GC_TRY_UTF8 && result == GC_ALLOCATION ? 0 : result;
  case GC_BASE64_ENCODE:
  case GC_BASE64_DECODE:
  case GC_BASE64_DECODE_INTO:
    return gc_base64(m, command, view, frame);
  case GC_EMIT:
    return gc_emit(m, view, kind, frame);
  case GC_CONTAINS:
  case GC_GET:
  case GC_GET_OR:
  case GC_REMOVE:
  case GC_INSERT:
  case GC_TRY_INSERT:
    if (!gc_keys(format))
      return GC_INVALID_OWNER;
    if (command != GC_TRY_INSERT)
      return gc_table(m, command, view, frame);
    result = gc_table(m, GC_INSERT, view, frame);
    frame[0] = !result;
    return result == GC_ALLOCATION ? 0 : result;
  default:
    break;
  }
  if (!view->whole)
    return GC_INVALID_OWNER;
  switch (command) {
  case GC_DROP:
    frame[0] = 0;
    return graphc_release(m, b->ticket);
  case GC_RESERVE:
  case GC_TRY_RESERVE:
    result = gc_grow(m, b, view->index, frame[4], 1);
    frame[0] = command == GC_TRY_RESERVE ? (uint64_t)!result : gc_capacity(b);
    return command == GC_TRY_RESERVE ? 0 : result;
  case GC_PUSH:
  case GC_TRY_PUSH:
  case GC_PUT:
    return gc_store(m, command, view, frame);
  case GC_TRY_EXTEND:
  case GC_EXTEND: {
    if (gc_keys(format) || b->owners || frame[1] == frame[4])
      return GC_INVALID_OWNER;
    GCView *other = &m->source;
    result = gc_view(m, format, frame + 4, other);
    if (result)
      return result;
    int promote = (b->format & GC_ASCII) && !(other->block.format & GC_ASCII) && other->count;
    result = other->count > UINT64_MAX - b->count
                 ? GC_ALLOCATION
                 : gc_resize(m, b, view->index, b->count + other->count, 0, promote,
                             other->count != 0);
    if (result == GC_ALLOCATION && command == GC_TRY_EXTEND) {
      frame[0] = 0;
      return 0;
    }
    if (result)
      return result;
    // Growing an earlier block may have relocated the source.
    result = gc_view(m, format, frame + 4, other);
    if (result)
      return result;
    if (other->count) {
      uint8_t *dst = gc_item(m, b, b->count);
      const uint8_t *src = gc_data(m, other);
      if (kind == GC_TEXT && !(b->format & GC_ASCII) && (other->block.format & GC_ASCII)) {
        for (uint64_t i = 0; i < other->count; ++i) {
          uint32_t point = src[i];
          memcpy(dst + 4 * i, &point, sizeof point);
        }
      } else {
        memcpy(dst, src, gc_block_stride(b->format) * other->count);
      }
    }
    b->count += other->count;
    gc_save(m, view->index, b);
    frame[0] = command == GC_TRY_EXTEND ? 1 : b->count;
    return 0;
  }
  case GC_SORT:
    if ((frame[5] & ~GC_BOXED) > GC_LEXICAL ||
        (frame[5] & GC_BOXED
             ? !(format & GC_OWNS_ITEM) || kind != GC_VECTOR || frame[4] >= GC_MAX_LANES
             : frame[4] >= (gc_keys(format) ? gc_keys(format) : gc_lanes(format))))
      return GC_INVALID_OWNER;
    if ((b->format & GC_INPUT_ASCII) && b->count > 1) {
      result = gc_resize(m, b, view->index, b->count, 1, 0, 1);
      if (result)
        return result;
    }
    gc_sort(m, b, frame[4], frame[5], frame);
    frame[0] = b->count;
    return 0;
  case GC_CLEAR: {
    uint64_t count = b->count;
    b->capacity = gc_capacity(b);
    b->count = 0;
    gc_reindex(m, b);
    gc_save(m, view->index, b);
    frame[0] = 0;
    return b->owners
               ? gc_discard_rows(m, gc_item(m, b, 0), b->owners, count, gc_stride(format))
               : 0;
  }
  default:
    return GC_INVALID_OWNER;
  }
}

_Noreturn void graphc_fail(int64_t, uint64_t, uint64_t, uint64_t);
void graphc_memory(GCMemory *m, uint64_t command, uint64_t high, uint64_t low, uint64_t site,
                   uint64_t *frame) {
  int result = graphc_dispatch(m, command, frame);
  if (result)
    graphc_fail(result, high, low, site);
}
