// Exercise the supervisor using private socket pairs and a C-only child.
// The child deliberately closes its channel before its computation ends.
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <sys/socket.h>
#include <unistd.h>

#define GRAPHC_ENTRY fixture
#define GRAPHC_MAX_INPUT 4096
#define GRAPHC_MAX_OUTPUT 4096
#define GRAPHC_LEASE_POOL 1
#define MAX_WORKERS 1
#define MAX_CONNECTIONS 2
#define MAX_CONCURRENT_PEERS 2
#define MAX_PEER_STEPS 20
#define MAX_SERVICE_TIMEOUT_MS 60000
#define MAX_SERVICE_SEED_JSON 1024
#define MAX_BACKLOG 4
#define DEFAULT_STEP_MS 1000
#define DEFAULT_CONNECTION_MS 2000
#define DEFAULT_SHUTDOWN_MS 1000
#define DEFAULT_HANDSHAKE_MS 1000
#define MAX_BUFFER_BYTES 4096
#define DEFAULT_BUFFER_BYTES 4096

#include "Frame.c"
#include "Guard.c"
static const struct spec integer = {.kind = INTEGER, .width = 1, .bits = 64};
static const struct spec *const state_type = &integer, *const reply_type = &integer;
static int idle_fd = -1;
#include "Net.c"
#include "Service.c"

static struct worker *worker;
void fixture(const int64_t *a, int64_t *b, const uint8_t *input, uint64_t n, uint8_t *out,
             uint64_t cap, uint64_t *written) {
  (void)a;
  (void)b;
  (void)input;
  (void)n;
  (void)out;
  (void)cap;
  (void)written;
  assert(!close(worker->done));
  for (;;)
    pause();
}

#ifdef GRAPHC_TRANSPORT
#include "graphc/Runtime/Transport.h"
static int reject_close(void *peer) {
  assert(peer);
  return GCTR_ABORTED;
}
static int false_eof(void *peer, void *data, size_t size, size_t *count) {
  assert(peer && data && size);
  // Report a real byte with a contradictory EOF status, not uninitialized data.
  ((uint8_t *)data)[0] = 0xFF;
  *count = 1;
  return GCTR_EOF;
}
static int unsafe_retry(void *peer, const void *data, size_t size, size_t *count) {
  assert(peer && data && size);
  *count = 1;
  return GCTR_READ;
}
static unsigned closed;
static void release(void *peer) {
  assert(peer);
  ++closed;
}
const GCTransport graphc_transport = {
    .read = false_eof, .write = unsafe_retry, .shutdown = reject_close, .close = release};
#else
static int reject_close(int fd, int how) {
  assert(fd >= 0 && how == SHUT_WR);
  errno = ENOTCONN;
  return -1;
}
#define shutdown reject_close
#endif

static int accepted_fd = -1;
static int sample(int64_t *now) { return accepted_fd < 0 && now_ms(now); }
#define accept(listener, address, length) accepted_fd
#define now_ms sample
#define main service_main
#include "Scheduler.c"
#undef main
#undef now_ms
#undef accept

static int check_clock(void) {
  int pair[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  struct task tasks[2] = {0};
  struct service s = {.tasks = tasks, .concurrency = 1};
  accepted_fd = pair[0];
  int status = admit(&s);
  assert(status == 3 && !s.active && !s.connected && tasks[1].peer.fd == -1);
  assert(fcntl(pair[0], F_GETFD) == -1 && errno == EBADF);
  assert(!close(pair[1]));
  return status;
}

static void check_channel(void) {
  struct service s = {.workers = 1, .step_ms = 2000, .listener.fd = -1};
  struct task controller = {.peer.fd = -1};
  struct reply reply = {0};
  s.tasks = &controller;
  worker = s.pool;
  worker->reply = &reply;
  assert(!launch(&s, &controller, worker));
  struct pollfd completion = {worker->done, POLLIN, 0};
  assert(poll(&completion, 1, 1500) == 1);
  assert(reap(&s, worker, 0) == STEP_PENDING);
  assert(s.running == 1 && worker->notified && worker->task == &controller);
  cancel_workers(&s);
  assert(!s.running && !s.cleanup_failed);
  assert(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
}

static void check_lease(void) {
  int pair[2], stream[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, stream));
  struct worker w = {0};
  assert(!exchange_lease(&w, pair[0], -1));
  assert(exchange_lease(&w, pair[0], stream[0]));
  assert(exchange_lease(&w, pair[1], -1));
  assert(w.idle_plus_one > 0);
  int flags = fcntl(w.idle_plus_one - 1, F_GETFD);
  assert(flags >= 0 && (flags & FD_CLOEXEC));
  assert(!close(stream[0]));
  assert(discard_idle(&w) && !w.idle_plus_one);
  char byte;
  assert(!read(stream[1], &byte, 1));
  assert(!close(stream[1]));
  assert(!close(pair[0]));
  assert(!exchange_lease(&w, pair[1], -1));
  assert(!close(pair[1]));
}

static void check_peer(enum phase phase) {
  int pair[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  struct service s = {.peer_bytes = 8, .connected = 1};
  struct task t = {.phase = phase, .event = SENT, .limit = 8, .peer.fd = pair[0]};
#ifdef GRAPHC_TRANSPORT
  t.transport = &s;
  unsigned before = closed;
#endif
  if (phase == READY)
    finish_peer(&s, &t, 0);
  else {
    if (phase == WRITING) {
      t.io = (struct buffer){calloc(1, 1), 1};
      assert(t.io.data);
      s.retained = 1;
    }
    transfer(&s, &t);
  }
  assert(t.event == DISCONNECTED && t.peer.fd == -1 && !s.connected && !s.retained);
#ifdef GRAPHC_TRANSPORT
  assert(closed == before + 1);
  assert(phase == READY ? s.peer_aborts == 1 : s.transport_errors == 1);
#endif
  assert(!close(pair[1]));
}

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "clock"))
    return check_clock();
  check_channel();
  check_lease();
  check_peer(READY);
#ifdef GRAPHC_TRANSPORT
  check_peer(READING);
  check_peer(WRITING);
#endif
  return 0;
}
