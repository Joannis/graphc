// Trusted test fixture for handling an existing external interface and
// detecting malformed responses, stale handles and wrong resource classes.
#include "graphc/Runtime/NativeBinding.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void record_drop(void *resource) {
  FILE *log = fopen("resource.log", "ab");
  if (!log || fputc(*(unsigned char *)resource, log) == EOF || fclose(log))
    abort();
  free(resource);
}

static int invoke(GCNativeCall *call) {
  if (!strcmp(call->name, "probe.track")) {
    if (call->input_words != 1 || call->output_words != 2)
      return 1;
    unsigned char *data = malloc(1);
    if (!data)
      return 1;
    *data = (unsigned char)call->arguments[0];
    call->created = (GCNativeResource){data, record_drop};
    return 0;
  }
  if (!strcmp(call->name, "probe.tick") || !strcmp(call->name, "probe.total")) {
    if (call->input_words != 1 || call->output_words != 1)
      return 1;
    call->result[0] = call->arguments[0];
    return 0;
  }
  if (!strcmp(call->name, "sensors.temperature")) {
    if (call->input_words != 1 || call->output_words != 1)
      return 1;
    if (call->arguments[0] == 0)
      return 1;
    double sample = call->arguments[0] == 42 ? 20.0 : -0.0;
    memcpy(call->result, &sample, sizeof sample);
    return 0;
  }
  if (!strcmp(call->name, "probe.new")) {
    call->created = (GCNativeResource){malloc(1), free};
    return !call->created.data;
  }
  if (!strcmp(call->name, "probe.read")) {
    call->result[0] = 1;
    return !call->resource;
  }
  if (!strcmp(call->name, "probe.flip")) {
    if (call->input_words != 2 || call->output_words != 2)
      return 1;
    call->result[0] = call->arguments[0];
    call->result[1] = call->arguments[0] ? !call->arguments[1] : 2;
    return 0;
  }
  return 1;
}

const GCNativeProvider graphc_native_probe = {GRAPHC_NATIVE_ABI, "probe", "1", invoke};
