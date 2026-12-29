#include <stdio.h>
#include <stdlib.h>

#define GRAPHC_STANDALONE_OUTPUT 1
#include "../../lib/Runtime/Memory.c"

_Noreturn void graphc_fail(int64_t code, uint64_t high, uint64_t low, uint64_t site) {
  (void)code;
  (void)high;
  (void)low;
  (void)site;
  abort();
}

static int maximum(void) {
  const uint64_t budget = UINT64_C(32) * 1024 * 1024;
  const uint64_t wireSize = GC_MAX_IO_BYTES, rawSize = wireSize / 4 * 3;
  uint8_t *input = calloc(1, rawSize + 1), *wire = malloc(wireSize + 1);
  uint8_t *arena = malloc(budget), *output = malloc(rawSize + 1);
  if (!input || !wire || !arena || !output)
    return 125;
  uint64_t bytes = gc_format(GC_BYTES, 1, 0), written, size;
  GCMemory m;
  if (graphc_init(&m, arena, budget, input + 1, rawSize, wire + 1, wireSize, &written))
    return 125;
  uint64_t frame[GC_FRAME_WORDS] = {bytes, UINT64_MAX, 0, rawSize, GC_BYTES};
  if (graphc_dispatch(&m, GC_BASE64_ENCODE, frame) ||
      m.peak != wireSize + GC_DESCRIPTOR_BYTES ||
      graphc_export(&m, bytes, frame[0], wire + 1, wireSize, &size) || size != wireSize ||
      graphc_release(&m, frame[0]) || graphc_used(&m))
    return 125;
  for (uint64_t i = 1; i <= wireSize; ++i)
    if (wire[i] != 'A')
      return 125;
  if (graphc_init(&m, arena, budget, wire + 1, wireSize, output + 1, rawSize, &written))
    return 125;
  gc_output_memory = &m;
  uint64_t decode[GC_FRAME_WORDS] = {bytes, UINT64_MAX, 0, wireSize};
  wire[100] = 0xc1;
  if (graphc_dispatch(&m, GC_BASE64_DECODE, decode) != GC_ASSERTION || m.peak || written ||
      m.allocations || graphc_used(&m))
    return 125;
  wire[100] = 'A';
  wire[wireSize] = '!';
  if (graphc_dispatch(&m, GC_BASE64_DECODE, decode) != GC_ASSERTION || m.peak || written)
    return 125;
  wire[wireSize] = 'A';
  if (graphc_dispatch(&m, GC_BASE64_DECODE, decode) ||
      m.peak != rawSize + GC_DESCRIPTOR_BYTES ||
      graphc_export(&m, bytes, decode[0], output + 1, rawSize, &size) || size != rawSize ||
      memcmp(input + 1, output + 1, rawSize) || graphc_release(&m, decode[0]) ||
      graphc_used(&m))
    return 125;
  gc_output_memory = NULL;
  free(output);
  free(arena);
  free(wire);
  free(input);
  return 0;
}

static int view(const uint8_t *input, size_t size, uint8_t *output, size_t capacity,
                int wide) {
  uint8_t arena[8192], bounded[1026];
  uint64_t format = gc_format(wide ? GC_TEXT : GC_BYTES, 1, 0), owner, written;
  GCMemory m;
  if (graphc_init(&m, arena, sizeof arena, NULL, 0, output, capacity, &written))
    return 125;
  // Invalid digits outside the selected view and an unaligned start.
  bounded[0] = '!';
  memcpy(bounded + 1, input, size);
  bounded[size + 1] = '!';
  uint64_t count = size;
  if (wide) {
    if (gc_utf8(&m, bounded, size + 2, &owner, 0, 0, 0))
      return 125;
    GCBlock b;
    gc_load(&m, 0, &b);
    count = b.count - 2;
  } else if (graphc_import(&m, format, bounded, size + 2, &owner)) {
    return 125;
  }
  uint64_t peak = m.peak;
  uint64_t used = graphc_used(&m);
  uint64_t frame[GC_FRAME_WORDS] = {format, owner, 1, count};
  int status = graphc_dispatch(&m, GC_BASE64_DECODE, frame);
  if (status)
    return m.peak == peak && graphc_used(&m) == used && !written && status == GC_ASSERTION
               ? 2
               : 125;
  uint64_t result;
  if (graphc_export(&m, gc_format(GC_BYTES, 1, 0), frame[0], output, capacity, &result))
    return 125;
  return fwrite(output, 1, result, stdout) == result ? 0 : 125;
}

static int deferred_output(void) {
  uint8_t arena[512], sink[16];
  GCMemory m;
  uint64_t bytes = gc_format(GC_BYTES, 1, 0), first, second, written;
  if (graphc_init(&m, arena, sizeof arena, NULL, 0, sink, sizeof sink, &written))
    return 125;
  memset(sink, 0xcc, sizeof sink);
  gc_output_memory = &m;
  if (graphc_import(&m, bytes, (const uint8_t *)"first", 5, &first) ||
      graphc_import(&m, bytes, (const uint8_t *)"second", 6, &second))
    return 125;
  uint64_t frame[GC_FRAME_WORDS] = {bytes, second, 0, UINT64_MAX};
  if (graphc_dispatch(&m, GC_EMIT, frame) || written != 6 || sink[0] != 0xcc ||
      gc_deferred.size != 6 || memcmp(gc_deferred.data, "second", 6))
    return 125;
  // Removing the leading owner relocates the staged payload.
  if (graphc_release(&m, first) || gc_deferred.data || memcmp(sink, "second", 6))
    return 125;
  uint64_t slice[GC_FRAME_WORDS] = {bytes, second, 1, 3};
  if (graphc_dispatch(&m, GC_EMIT, slice) || written != 9 || sink[6] != 0xcc ||
      gc_deferred.start != 6 || gc_deferred.size != 3 || memcmp(gc_deferred.data, "eco", 3))
    return 125;
  // Last-owner cleanup leaves the staged bytes readable until reuse.
  uint64_t drop[GC_FRAME_WORDS] = {bytes, second, 0, UINT64_MAX};
  if (graphc_dispatch(&m, GC_DROP, drop) || graphc_used(&m) || !gc_deferred.data ||
      memcmp(gc_deferred.data, "eco", 3))
    return 125;
  if (graphc_import(&m, bytes, (const uint8_t *)"changed", 7, &first) || gc_deferred.data ||
      memcmp(sink, "secondeco", 9))
    return 125;
  uint64_t emit[GC_FRAME_WORDS] = {bytes, first, 0, UINT64_MAX};
  if (graphc_dispatch(&m, GC_EMIT, emit) || written != 16 || !gc_deferred.data)
    return 125;
  uint64_t put[GC_FRAME_WORDS] = {bytes, first, 0, UINT64_MAX, 0, 'X'};
  if (graphc_dispatch(&m, GC_PUT, put) || gc_deferred.data ||
      memcmp(sink, "secondecochanged", 16))
    return 125;
  uint64_t shortOutput[GC_FRAME_WORDS] = {bytes, first, 0, UINT64_MAX};
  if (graphc_dispatch(&m, GC_EMIT, shortOutput) != GC_OUTPUT_LIMIT || written != 16 ||
      gc_deferred.data || memcmp(sink, "secondecochanged", 16) || graphc_release(&m, first))
    return 125;
  return 0;
}

// Compare every possible 24-bit input against direct bit extraction.
static int all_triples(void) {
  enum { Batch = 4096 };
  uint8_t raw[Batch * 3], wire[Batch * 4], decoded[Batch * 3];
  for (uint32_t base = 0; base < (1u << 24); base += Batch) {
    for (unsigned i = 0; i < Batch; ++i) {
      raw[3 * i] = (uint8_t)((base + i) >> 16);
      raw[3 * i + 1] = (uint8_t)((base + i) >> 8);
      raw[3 * i + 2] = (uint8_t)(base + i);
    }
    gc_base64_encode(raw, sizeof raw, wire);
    for (unsigned i = 0; i < Batch; ++i)
      for (unsigned j = 0; j < 4; ++j)
        if (wire[4 * i + j] != gc_base64_alphabet[((base + i) >> (18 - 6 * j)) & 63])
          return 1;
    uint64_t size;
    if (gc_base64_size(wire, sizeof wire, 1, &size) || size != sizeof raw)
      return 1;
    gc_base64_decode(wire, 1, decoded, size);
    if (memcmp(decoded, raw, sizeof raw))
      return 1;
  }
  return 0;
}

// Exercise every byte in every position across four validation blocks.
static int byte_domain(void) {
  uint8_t wire[256];
  memset(wire, 'A', sizeof wire);
  for (size_t i = 0; i < sizeof wire; ++i) {
    for (unsigned c = 0; c < 256; ++c) {
      wire[i] = (uint8_t)c;
      uint64_t count;
      int expected = gc_base64_digit(c) >= 0 ? 0 : GC_B64_DIGIT;
      if (c == '=')
        expected = i == sizeof wire - 1 ? 0 : GC_B64_PADDING;
      if (gc_base64_size(wire, sizeof wire, 1, &count) != expected)
        return 1;
    }
    wire[i] = 'A';
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "domain"))
    return byte_domain() || all_triples();
  if (argc == 2 && !strcmp(argv[1], "maximum"))
    return maximum();
  if (argc == 2 && !strcmp(argv[1], "deferred"))
    return deferred_output();
  if (argc == 2 && !strcmp(argv[1], "paths")) {
#ifdef GC_BASE64_NEON
    return puts("neon") < 0 ? 125 : 0;
#elif defined(GC_BASE64_SSSE3)
    if (gc_has_vbmi())
      return puts("vbmi") < 0 ? 125 : 0;
    if (gc_has_avx2())
      return puts("avx2") < 0 ? 125 : 0;
    return puts(gc_base64_has_ssse3() ? "ssse3" : "scalar") < 0 ? 125 : 0;
#else
    return puts("scalar") < 0 ? 125 : 0;
#endif
  }
  uint8_t input[1026], output[1370], arena[512];
  size_t size = fread(input + 1, 1, sizeof input - 1, stdin);
  if (argc != 2 || size > 1024 || !feof(stdin) || ferror(stdin))
    return 125;
  memset(output, 0xCD, sizeof output);
  uint8_t *unaligned = output + 1;
  if (!strcmp(argv[1], "encode")) {
    gc_base64_encode(input + 1, size, unaligned);
    size = ((size + 2) / 3) * 4;
  } else if (!strcmp(argv[1], "decode")) {
    uint64_t decoded;
    int status = gc_base64_size(input + 1, size, 1, &decoded);
    if (status)
      return -status;
    gc_base64_decode(input + 1, 1, unaligned, decoded);
    size = decoded;
  } else if (!strcmp(argv[1], "slice") || !strcmp(argv[1], "wide")) {
    return view(input + 1, size, unaligned, sizeof output - 1, !strcmp(argv[1], "wide"));
  } else if (!strcmp(argv[1], "append")) {
    GCMemory m;
    uint64_t budget = 55, written, owner;
    uint64_t bytes = gc_format(GC_BYTES, 1, 0);
    if (graphc_init(&m, arena, budget, input + 1, size, output, sizeof output, &written) ||
        graphc_import(&m, bytes, (const uint8_t *)"prefix", 6, &owner))
      return 125;
    uint64_t frame[GC_FRAME_WORDS] = {bytes, owner,      0, UINT64_MAX,
                                      bytes, UINT64_MAX, 0, size};
    uint64_t used = graphc_used(&m), peak = m.peak;
    if (graphc_dispatch(&m, GC_BASE64_DECODE_INTO, frame))
      return 125;
    if (frame[0] > 1 || (frame[0] ? frame[2] != 0 : frame[1] != 0 || frame[2] > 3))
      return 125;
    int status = frame[0] ? 0 : (int)(frame[2] + 1);
    if (status && (graphc_used(&m) != used || m.peak != peak || written))
      return 125;
    uint64_t result;
    if (graphc_export(&m, bytes, owner, unaligned, sizeof output - 1, &result))
      return 125;
    if (fwrite(unaligned, 1, result, stdout) != result)
      return 125;
    return status;
  } else {
    return 125;
  }
  if (output[0] != 0xCD || output[size + 1] != 0xCD)
    return 125;
  return fwrite(unaligned, 1, size, stdout) == size ? 0 : 125;
}
