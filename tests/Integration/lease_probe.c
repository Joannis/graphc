#define _POSIX_C_SOURCE 200809L
#include "graphc/Runtime/NativeBinding.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef TEST_POOL
#include "graphc/Runtime/NativeOptions.h"
#include <sys/socket.h>
#include <sys/un.h>

static int dial(void) {
  const char *path = graphc_native_option("socket");
  struct sockaddr_un address = {0};
  if (!path || strlen(path) >= sizeof address.sun_path)
    return -1;
  address.sun_family = AF_UNIX;
  memcpy(address.sun_path, path, strlen(path) + 1);
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  if (connect(fd, (struct sockaddr *)&address, sizeof address)) {
    close(fd);
    return -1;
  }
  return fd;
}
#endif

struct resource {
  int fd;
  int reused, fail_release;
};
static unsigned destructions;

static void destroy(void *opaque) {
  struct resource *r = opaque;
  ++destructions;
#ifdef TEST_POOL
  if (!graphc_lease_offer(r->fd))
#endif
    if (close(r->fd))
      graphc_native_release_failed();
  if (r->fail_release)
    graphc_native_release_failed();
  free(r);
}

static int invoke(GCNativeCall *call) {
  if (!strcmp(call->name, "test.open")) {
    struct resource *r = calloc(1, sizeof *r);
    if (!r)
      return 1;
    r->fd = -1;
#ifdef TEST_POOL
    r->fd = graphc_lease_take();
    r->reused = r->fd >= 0;
    if (r->fd < 0)
      r->fd = dial();
#else
    if (r->fd < 0)
      r->fd = open("/dev/null", O_RDONLY);
#endif
    if (r->fd < 0) {
      free(r);
      return 1;
    }
    call->created = (GCNativeResource){r, destroy};
    return 0;
  }
  if (!strcmp(call->name, "test.destroyed")) {
    *call->result = destructions;
    return 0;
  }
  if (!strcmp(call->name, "test.read")) {
    struct resource *r = call->resource;
    if (fcntl(r->fd, F_GETFD) < 0)
      return 1;
#ifdef TEST_POOL
    char value = (char)call->arguments[2];
    if (write(r->fd, &value, 1) != 1)
      return 1;
#endif
    r->fail_release = call->arguments[2] == 121;
    if (call->arguments[2] == 120)
      sleep(2);
    *call->result = r->reused ? 66 : 65;
    return 0;
  }
  return 1;
}
const GCNativeProvider graphc_native_probe = {GRAPHC_NATIVE_ABI, "probe", "1", invoke};
