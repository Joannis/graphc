#include <stdio.h>
#include <stdlib.h>

#include "../../lib/Runtime/Memory.c"

_Noreturn void graphc_fail(int64_t code, uint64_t high, uint64_t low, uint64_t site) {
  (void)code;
  (void)high;
  (void)low;
  (void)site;
  abort();
}

int main(int argc, char **argv) {
  uint8_t input[1025], output[1370], arena[512];
  size_t size = fread(input + 1, 1, sizeof input - 1, stdin);
  if (argc != 2 || !feof(stdin) || ferror(stdin))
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
  } else if (!strcmp(argv[1], "append")) {
    GCMemory m;
    uint64_t budget = 55, written, owner;
    uint64_t bytes = gc_format(GC_BYTES, 1, 0);
    if (graphc_init(&m, arena, budget, input + 1, size, output, sizeof output, &written) ||
        graphc_import(&m, bytes, (const uint8_t *)"prefix", 6, &owner))
      return 125;
    uint64_t frame[GC_FRAME_WORDS] = {bytes, owner,      0, UINT64_MAX,
                                      bytes, UINT64_MAX, 0, size};
    if (graphc_dispatch(&m, GC_BASE64_DECODE_INTO, frame))
      return 125;
    if (frame[0] > 1 || (frame[0] ? frame[2] != 0 : frame[1] != 0 || frame[2] > 3))
      return 125;
    int status = frame[0] ? 0 : (int)(frame[2] + 1);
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
