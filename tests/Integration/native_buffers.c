// Trusted test adapter. Return malformed results only on designated inputs.
#include "graphc/Runtime/NativeBinding.h"
#include <string.h>

static int invoke(GCNativeCallV2 *call) {
  GCNativeSpan *in = call->inputs;
  GCNativeBuffer *out = &call->output;
  const int64_t *words = call->base.arguments;
  if (!strcmp(call->base.name, "demo.count")) {
    if (call->count != 3 || in[0].kind != GC_NATIVE_BYTES || in[1].kind != GC_NATIVE_UTF8 ||
        in[2].kind || in[2].data || in[2].size || call->base.input_words != 7 || out->kind ||
        out->data || out->capacity)
      return 1;
    for (unsigned i = 0; i < 6; i++)
      if (words[i])
        return 2;
    call->base.result[0] = (int64_t)(in[0].size + in[1].size) + words[6];
    return 0;
  }
  if (!strcmp(call->base.name, "demo.zero"))
    return call->count || out->kind != GC_NATIVE_UTF8 || out->capacity != 64;
  if (call->count != 1 || call->base.input_words != 3 || words[0] || words[1] || words[2] ||
      call->base.output_words != 1 || out->capacity != GC_NATIVE_MAX_BYTES ||
      in->size > out->capacity || !in->data || !out->data || in->kind != out->kind)
    return 1;

  if (in->kind == GC_NATIVE_UTF8 && in->size == 1) {
    switch (*in->data) {
    case 'u':
      *out->data = 0xff;
      out->written = 1;
      return 0;
    case 'p':
      call->base.result[0] = 1;
      return 0;
    case 'l':
      out->written = out->capacity + 1;
      return 0;
    case 'b':
      out->data++;
      return 0;
    case 'x':
      return 3;
    }
  }
  if (in->kind == GC_NATIVE_I64 && in->size == 8) {
    out->written = 1;
    return 0;
  }
  memcpy(out->data, in->data, in->size);
  out->written = in->size;
  return 0;
}

const GCNativeProviderV2 graphc_native_2_buffers = {GRAPHC_NATIVE_ABI_V2, "buffers", "2",
                                                    invoke};
