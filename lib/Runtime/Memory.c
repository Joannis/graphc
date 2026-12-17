// Allocation-free after initialization. This source is shared by the isolated
// worker and generated C hosts. All unaligned arena I/O goes through memcpy.
#ifndef GRAPHC_MEMORY_H
#include "Memory.h"
#endif
#include <string.h>

_Static_assert(sizeof(GCBlock) == GC_DESCRIPTOR_BYTES,
               "unexpected collection descriptor size");

// Check the host-supplied spans before touching the context or the output
// counter. Avoid adding byte counts to addresses or comparing unrelated
// pointers directly. The host still owns and vouches for each backing span.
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
      return 1;
    }
    if (b->ticket < ticket)
      low = mid + 1;
    else
      high = mid;
  }
  return 0;
}

static int gc_alloc(GCMemory *m, uint64_t format, uint64_t capacity, uint64_t *ticket) {
  *ticket = 0;
  if (!gc_valid_format(format))
    return GC_INVALID_OWNER;
  uint64_t freeBytes = m->budget - graphc_used(m);
  if (freeBytes < sizeof(GCBlock) ||
      capacity > (freeBytes - sizeof(GCBlock)) / gc_cost(format) ||
      m->allocations >= INT64_MAX)
    return GC_ALLOCATION;
  GCBlock b = {++m->allocations, format, m->payload, 0, capacity, capacity * gc_cost(format)};
  if (gc_keys(format))
    memset(m->region + b.offset + gc_stride(format) * capacity, 0,
           capacity * 2 * sizeof(uint32_t));
  gc_save(m, m->live++, &b);
  m->payload += b.size;
  gc_account(m);
  *ticket = b.ticket;
  return 0;
}

int graphc_release(GCMemory *m, uint64_t ticket) {
  GCBlock b;
  uint64_t index;
  if (!gc_find(m, ticket, &b, &index))
    return GC_INVALID_OWNER;
  m->payload -= b.size;
  if (b.size && b.offset < m->payload)
    memmove(m->region + b.offset, m->region + b.offset + b.size, m->payload - b.offset);
  --m->live;
  for (; index < m->live; ++index) {
    GCBlock next;
    gc_load(m, index + 1, &next);
    next.offset -= b.size;
    gc_save(m, index, &next);
  }
  return 0;
}

static uint64_t gc_hash(const uint8_t *bytes, uint64_t words) {
  uint64_t hash = UINT64_C(0x9e3779b97f4a7c15);
  for (uint64_t i = 0; i < words; ++i) {
    uint64_t word;
    memcpy(&word, bytes + 8 * i, 8);
    hash ^= word;
    hash = (hash ^ (hash >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    hash = (hash ^ (hash >> 27)) * UINT64_C(0x94d049bb133111eb);
    hash ^= hash >> 31;
  }
  return hash;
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
  return m->region + b->offset + gc_stride(b->format) * i;
}

// One-based dense index and the matching (or first vacant) slot.
typedef struct {
  uint32_t entry, slot;
} GCProbe;

static GCProbe gc_probe(const GCMemory *m, const GCBlock *b, const uint8_t *key) {
  uint64_t size = 2 * b->capacity, keys = gc_keys(b->format);
  if (!size)
    return (GCProbe){0, 0};
  uint64_t slot = gc_hash(key, keys) % size;
  for (;;) {
    uint32_t entry = gc_entry(m, b, slot);
    if (!entry || !memcmp(key, gc_item(m, b, entry - 1), keys * 8))
      return (GCProbe){entry, (uint32_t)slot};
    slot = (slot + 1) % size;
  }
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
    uint64_t home = gc_hash(gc_item(m, b, candidate - 1), gc_keys(b->format)) % size;
    if ((slot + size - home) % size < (i + size - home) % size) {
      gc_index(m, b, slot, candidate);
      slot = i;
    }
  }
  gc_index(m, b, slot, 0);
}

static int gc_grow(GCMemory *m, GCBlock *b, uint64_t index, uint64_t minimum, int exact) {
  if (minimum <= b->capacity)
    return 0;
  uint64_t extra = (m->budget - graphc_used(m)) / gc_cost(b->format);
  if (minimum - b->capacity > extra)
    return GC_ALLOCATION;
  uint64_t capacity = minimum;
  if (!exact) {
    // Double when possible. Near the ceiling use half of the remaining
    // headroom, avoiding a full table rehash on every last insertion.
    uint64_t growth = b->capacity <= extra ? b->capacity : (extra + 1) / 2;
    if (minimum < b->capacity + growth)
      capacity = b->capacity + growth;
  }
  uint64_t delta = (capacity - b->capacity) * gc_cost(b->format);
  uint64_t end = b->offset + b->size;
  if (end < m->payload)
    memmove(m->region + end + delta, m->region + end, m->payload - end);
  for (uint64_t j = index + 1; j < m->live; ++j) {
    GCBlock next;
    gc_load(m, j, &next);
    next.offset += delta;
    gc_save(m, j, &next);
  }
  b->capacity = capacity;
  b->size += delta;
  m->payload += delta;
  gc_reindex(m, b);
  gc_save(m, index, b);
  gc_account(m);
  return 0;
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

int graphc_import(GCMemory *m, uint64_t format, const uint8_t *data, uint64_t size,
                  uint64_t *ticket) {
  if (!ticket || !gc_valid_format(format) || (!data && size) || size % gc_stride(format))
    return GC_INVALID_OWNER;
  uint64_t count = size / gc_stride(format);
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

int graphc_export(const GCMemory *m, uint64_t format, uint64_t ticket, uint8_t *data,
                  uint64_t capacity, uint64_t *size) {
  uint64_t index;
  GCBlock b;
  if (!size || !gc_find(m, ticket, &b, &index) || b.format != format)
    return GC_INVALID_OWNER;
  *size = gc_stride(format) * b.count;
  if (*size > capacity || (!data && *size))
    return GC_OUTPUT_LIMIT;
  const uint8_t *in = m->region + b.offset;
  if (gc_kind(format) == GC_BYTES) {
    if (*size)
      memcpy(data, in, *size);
  } else if (gc_kind(format) == GC_TEXT) {
    for (uint64_t i = 0; i < *size; i += 4) {
      uint32_t point;
      memcpy(&point, in + i, 4);
      gc_write_be(data + i, point, 4);
    }
  } else {
    for (uint64_t i = 0; i < *size; i += 8) {
      uint64_t word;
      memcpy(&word, in + i, 8);
      gc_write_be(data + i, word, 8);
    }
  }
  return 0;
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
    if (!gc_find(m, d[0], &view->block, &view->index) || view->block.format != format)
      return GC_INVALID_OWNER;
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

static const uint8_t *gc_data(const GCMemory *m, const GCView *view) {
  if (view->input)
    return view->start ? m->input + view->start : m->input;
  return gc_item(m, &view->block, view->start);
}

static uint64_t gc_lane(const uint8_t *data, uint64_t format, uint64_t lane) {
  if (gc_kind(format) == GC_BYTES)
    return *data;
  if (gc_kind(format) == GC_TEXT) {
    uint32_t word;
    memcpy(&word, data, 4);
    return word;
  }
  uint64_t word;
  memcpy(&word, data + lane * 8, 8);
  return word;
}

static uint64_t gc_order(const GCMemory *m, const GCBlock *b, uint64_t i, uint64_t lane,
                         uint64_t order) {
  uint64_t x = gc_lane(gc_item(m, b, i), b->format, lane);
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

static void gc_swap(GCMemory *m, const GCBlock *b, uint64_t i, uint64_t j,
                    uint64_t *scratch) {
  uint8_t *a = gc_item(m, b, i), *other = gc_item(m, b, j);
  uint64_t stride = gc_stride(b->format);
  memcpy(scratch, a, stride);
  memcpy(a, other, stride);
  memcpy(other, scratch, stride);
}

static void gc_sift(GCMemory *m, const GCBlock *b, uint64_t root, uint64_t count,
                    uint64_t lane, uint64_t order, uint64_t *scratch) {
  while (root < count / 2) {
    uint64_t child = 2 * root + 1;
    if (child + 1 < count &&
        gc_order(m, b, child, lane, order) < gc_order(m, b, child + 1, lane, order))
      ++child;
    if (gc_order(m, b, root, lane, order) >= gc_order(m, b, child, lane, order))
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

static int gc_emit(GCMemory *m, const GCView *v, uint64_t kind, uint64_t *out) {
  if (!m->written || *m->written > m->capacity)
    return GC_INVALID_OWNER;
  uint64_t start = *m->written;
  const uint8_t *data = gc_data(m, v);
  if (kind == GC_BYTES) {
    if (v->count > m->capacity - start)
      return GC_OUTPUT_LIMIT;
    if (v->count)
      memcpy(m->sink + start, data, v->count);
    *out = v->count;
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

static int gc_table(GCMemory *m, uint64_t command, GCView *v, uint64_t *frame) {
  GCBlock *b = &v->block;
  uint64_t format = b->format, keys = gc_keys(format);
  if (!keys)
    return GC_INVALID_OWNER;
  const uint8_t *key = (const uint8_t *)(frame + 4);
  GCProbe p = gc_probe(m, b, key);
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
    const uint8_t *value = entry ? gc_item(m, b, entry - 1) : key;
    memmove(frame, value + keys * 8, (gc_lanes(format) - keys) * 8);
    return 0;
  }
  case GC_REMOVE:
    if (!v->whole)
      return GC_INVALID_OWNER;
    if (entry) {
      gc_remove(m, b, p.slot, entry);
      gc_save(m, v->index, b);
    }
    frame[0] = !!entry;
    return 0;
  case GC_INSERT:
    if (!v->whole)
      return GC_INVALID_OWNER;
    if (!entry) {
      if (b->count == b->capacity) {
        int result = gc_grow(m, b, v->index, b->count + 1, 0);
        if (result)
          return result;
        p = gc_probe(m, b, key);
      }
      gc_index(m, b, p.slot, (uint32_t)(b->count + 1));
      ++b->count;
      gc_save(m, v->index, b);
    }
    memcpy(gc_item(m, b, entry ? entry - 1 : b->count - 1), key, gc_stride(format));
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
  if (push && b->count == b->capacity) {
    int result = gc_grow(m, b, v->index, b->count + 1, 0);
    if (result) {
      frame[0] = 0;
      return command == GC_TRY_PUSH ? 0 : result;
    }
  }
  uint8_t *dst = gc_item(m, b, index);
  if (kind == GC_BYTES)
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
  case GC_ALLOC:
  case GC_TRY_ALLOC: {
    int result = gc_alloc(m, frame[0], frame[1], &frame[0]);
    return command == GC_TRY_ALLOC && result == GC_ALLOCATION ? 0 : result;
  }
  default:
    break;
  }
  uint64_t format = frame[0], kind = gc_kind(format);
  GCView *view = &m->target;
  int result = gc_view(m, format, frame + 1, view);
  if (result)
    return result;
  GCBlock *b = &view->block;
  switch (command) {
  case GC_LENGTH:
    frame[0] = view->count;
    return 0;
  case GC_CAPACITY:
    frame[0] = view->whole ? b->capacity : view->count;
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
    const uint8_t *data = gc_data(m, view) + frame[4] * gc_stride(format);
    if (kind == GC_TEXT || kind == GC_BYTES)
      frame[0] = gc_lane(data, format, 0);
    else
      memcpy(frame, data, gc_stride(format));
    return 0;
  }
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
    frame[0] = command == GC_TRY_RESERVE ? (uint64_t)!result : b->capacity;
    return command == GC_TRY_RESERVE ? 0 : result;
  case GC_PUSH:
  case GC_TRY_PUSH:
  case GC_PUT:
    return gc_store(m, command, view, frame);
  case GC_TRY_EXTEND:
  case GC_EXTEND: {
    if (gc_keys(format) || frame[1] == frame[4])
      return GC_INVALID_OWNER;
    GCView *other = &m->source;
    result = gc_view(m, format, frame + 4, other);
    if (result)
      return result;
    result = other->count > UINT64_MAX - b->count
                 ? GC_ALLOCATION
                 : gc_grow(m, b, view->index, b->count + other->count, 0);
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
    if (other->count)
      memcpy(gc_item(m, b, b->count), gc_data(m, other), gc_stride(format) * other->count);
    b->count += other->count;
    gc_save(m, view->index, b);
    frame[0] = command == GC_TRY_EXTEND ? 1 : b->count;
    return 0;
  }
  case GC_SORT:
    if (frame[4] >= (gc_keys(format) ? gc_keys(format) : gc_lanes(format)) ||
        frame[5] > GC_FLOAT64)
      return GC_INVALID_OWNER;
    gc_sort(m, b, frame[4], frame[5], frame);
    frame[0] = b->count;
    return 0;
  case GC_CLEAR:
    b->count = 0;
    gc_reindex(m, b);
    gc_save(m, view->index, b);
    frame[0] = 0;
    return 0;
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
