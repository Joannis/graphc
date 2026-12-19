// Use the real C command and recording adapters with a tiny C fixture.
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fault(const char *name) {
  const char *selected = getenv("GRAPHC_TEST_IO");
  return selected && !strcmp(name, selected);
}

static int format(char *buffer, size_t size, const char *pattern, ...) {
  if (fault("format"))
    return -1;
  if (fault("truncate"))
    return (int)size;
  va_list args;
  va_start(args, pattern);
  int result = vsnprintf(buffer, size, pattern, args);
  va_end(args);
  return result;
}

static int acquired, released;
static int sample(clockid_t id, struct timespec *ts) {
  if (fault("clock") || acquired) {
    errno = EIO;
    return -1;
  }
  return clock_gettime(id, ts);
}

static ssize_t transfer(int fd, const void *data, size_t size) {
  static int attempts;
  if (fault("short")) {
    if (!attempts++) {
      errno = EINTR;
      return -1;
    }
    size = 1;
  }
  if (fault("write")) {
    errno = ENOSPC;
    return -1;
  }
  return write(fd, data, size);
}

static int consume(int fd) {
  int rc = close(fd);
  if (fault("close")) {
    assert(!rc);
    errno = EIO;
    return -1;
  }
  return rc;
}

#define GRAPHC_COUNT 0
#define GRAPHC_ENTRY fixture
#include "Guard.c"
#undef snprintf
#define snprintf format
#include "Frame.c"
#undef snprintf
static const struct spec number = {.kind = FLOATING, .width = 1, .bits = 64};
static const struct spec *const signature[] = {&number};
#define GRAPHC_NATIVE_COUNT 2
#define GRAPHC_NATIVE_SITES 2
#define GRAPHC_NATIVE_CALLS 2
#define GRAPHC_NATIVE_RESOURCES 1
#define GRAPHC_NATIVE_RECORD 256
#define GRAPHC_DEADLINE_MS 2000
#include "graphc/Runtime/NativeBinding.h"
#define clock_gettime sample
#include "Native.c"
#undef clock_gettime

static void failed_destroy(void *data) {
  assert(data);
  graphc_native_release_failed();
}
static void release(void *data) {
  assert(data == &acquired && acquired && !released);
  released = 1;
}
static void require_release(void) { assert(acquired && released); }
static int invoke(GCNativeCall *call) {
  if (!strcmp(call->name, "acquire")) {
    acquired = 1;
    call->created = (GCNativeResource){&acquired, release};
    return 0;
  }
  if (fault("release")) {
    call->created = (GCNativeResource){call, failed_destroy};
    return 1;
  }
  double value = 3.25;
  memcpy(call->result, &value, sizeof value);
  return 0;
}

static const GCNativeProvider provider = {GRAPHC_NATIVE_ABI, "fixture", "1", invoke};
static const struct spec handle = {.kind = RECORD, .width = 2};
static const struct native_operation native_operations[2] = {{.provider = &provider,
                                                              .library = "fixture",
                                                              .version = "1",
                                                              .name = "read",
                                                              .maximum = 1,
                                                              .result = &number},
                                                             {.provider = &provider,
                                                              .library = "fixture",
                                                              .version = "1",
                                                              .name = "acquire",
                                                              .maximum = 1,
                                                              .result = &handle,
                                                              .mode = NATIVE_CREATE}};
static const struct native_site native_sites[3] = {{0}, {.position = 1, .operation = 1}};
static const char record_header[] = "{\"calls\":[";
#define write transfer
#define close consume
#include "NativeRecord.c"
#undef close
#undef write
#define main host_main
#include "FrameCommand.c"
#undef main

// Register before native_begin. The final check runs after emergency
// cleanup if the post-invocation clock read fails on a successful creator.
int main(int argc, char **argv) {
  if (fault("after_acquire"))
    assert(!atexit(require_release));
  return host_main(argc, argv);
}

void fixture(const int64_t *args, int64_t *out) {
  (void)args;
  int64_t frame[4] = {0};
  if (fault("after_acquire")) {
    graphc_external(0, 0, 1, 0, 2, frame);
    abort();
  }
  graphc_external(0, 0, 0, 0, 1, frame);
  *out = frame[0];
}
