// Standalone service transport ABI. The supervisor owns the nonblocking
// socket and invokes callbacks on its event loop. Never run graph code here.
#ifndef GRAPHC_TRANSPORT_H
#define GRAPHC_TRANSPORT_H
#ifndef GRAPHC_NATIVE_OPTIONS_H
#include "graphc/Runtime/NativeOptions.h"
#endif
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GRAPHC_TRANSPORT_ABI 1

// A readiness result requests a retry of the SAME operation on that event.
// A successful read or write must transfer 1..size bytes and report the
// count. EOF is an orderly peer shutdown. An aborted stream is truncated
// and must never be treated as EOF. Errors retire just this peer.
enum {
  GCTR_OK = 0,
  GCTR_READ = 1,
  GCTR_WRITE = 2,
  GCTR_EOF = 3,
  GCTR_ERROR = 4,
  GCTR_ABORTED = 5,
};

typedef struct {
  uint32_t abi;
  const char *library;
  const char *version;
  // Once per launcher, before opening the listener. NULL means failure.
  void *(*configure)(void);
  void (*destroy)(void *configuration);
  // One resource per accepted peer. Never close the borrowed descriptor.
  void *(*open)(void *configuration, int fd);
  int (*handshake)(void *peer);
  int (*read)(void *peer, void *data, size_t size, size_t *count);
  int (*write)(void *peer, const void *data, size_t size, size_t *count);
  // True only when a read can deliver already buffered data without poll.
  int (*pending)(void *peer);
  // Nonblocking graceful close. The host enforces a deadline.
  int (*shutdown)(void *peer);
  // Always called once for every successful open, even on cancellation.
  void (*close)(void *peer);
} GCTransport;

extern const GCTransport graphc_transport;

#ifdef __cplusplus
}
#endif
#endif
