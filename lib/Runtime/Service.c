// graphc.service/1 standalone supervisor. This follows the typed frame adapter
// and TCP transport in the generated driver. The parent never enters graph code.
#include <limits.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>

#ifdef GRAPHC_MEMORY_BYTES
extern void GRAPHC_ENTRY(const int64_t *, int64_t *, const uint8_t *, uint64_t, uint8_t *,
                         uint64_t, uint64_t *, GCMemory *);
#else
extern void GRAPHC_ENTRY(const int64_t *, int64_t *, const uint8_t *, uint64_t, uint8_t *,
                         uint64_t, uint64_t *);
#endif

// Lexicographic record layout and ordered enum labels from serviceSignature.
enum event_kind {
  START,
  BOUND,
  LISTENING,
  ACCEPTED,
  RECEIVED,
  PEER_EOF,
  SENT,
  CLOSED,
  TIMEOUT,
  DISCONNECTED,
  SHUTDOWN
};
enum action_kind { BIND, LISTEN, ACCEPT, RECEIVE, SEND, CLOSE, STOP };
enum { EVENT_WORDS = 7, ACTION_WORDS = 5 };
struct reply {
  int64_t words[64];
  uint64_t written;
  int complete;
#ifdef GRAPHC_LEASE_POOL
  int returned;
#endif
#ifdef GRAPHC_STATE_BYTES
  uint64_t state_bytes;
  uint8_t packed[GRAPHC_STATE_BYTES];
#endif
  uint8_t bytes[GRAPHC_MAX_OUTPUT];
};

// The controller owns the listener. Every other slot exclusively owns one
// connection from accept through the terminal event, including while queued.
enum phase { UNUSED, READY, RUNNING, ACCEPTING, NEGOTIATING, READING, WRITING, DRAINING };
struct buffer {
  uint8_t *data;
  size_t size;
};
struct state {
#ifdef GRAPHC_STATE_BYTES
  struct buffer packed;
#else
  int64_t words[64];
#endif
};
struct task {
  enum phase phase;
  struct channel peer;
#ifdef GRAPHC_TRANSPORT
  void *transport;
  short wait;
  int established;
#endif
  enum event_kind event;
  unsigned steps;
  int eof;
  int64_t count, deadline, until;
  struct buffer io;
  size_t limit;
  struct state state;
};
struct worker {
  struct task *task;
  struct reply *reply;
  int64_t until;
  pid_t pid;
  int done, notified;
#ifdef GRAPHC_LEASE_POOL
  int idle_plus_one;
#endif
};

#ifdef GRAPHC_LEASE_POOL
// Fork transfers the idle descriptor to one worker. The child can send a
// clean descriptor back over its private completion channel. Closing the
// channel without receiving disposes of any queued rights in the kernel.
static inline int discard_idle(struct worker *w) {
  int fd = w->idle_plus_one - 1;
  w->idle_plus_one = 0;
  return fd < 0 || !close(fd);
}

static int exchange_lease(struct worker *w, int channel, int send_fd) {
  union {
    struct cmsghdr align;
    unsigned char bytes[CMSG_SPACE(sizeof(int))];
  } control;
  memset(&control, 0, sizeof control);
  char byte = 1;
  struct iovec part = {&byte, 1};
  struct msghdr msg = {0};
  msg.msg_iov = &part;
  msg.msg_iovlen = 1;
  msg.msg_control = control.bytes;
  msg.msg_controllen = sizeof control.bytes;
  if (send_fd >= 0) {
    struct cmsghdr *header = CMSG_FIRSTHDR(&msg);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(header), &send_fd, sizeof send_fd);
    ssize_t sent;
    do {
      sent = sendmsg(channel, &msg, MSG_DONTWAIT);
    } while (sent < 0 && errno == EINTR);
    return sent == 1;
  }
  // Expect exactly one reset descriptor on a successful, reaped step
  // which explicitly advertised a transfer. Discard all unexpected rights.
  ssize_t n;
  do {
    n = recvmsg(channel, &msg, MSG_DONTWAIT);
  } while (n < 0 && errno == EINTR);
  if (n != 1)
    return 0;
  int ok = byte == 1 && !(msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC));
  for (struct cmsghdr *h = CMSG_FIRSTHDR(&msg); h; h = CMSG_NXTHDR(&msg, h)) {
    if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS ||
        h->cmsg_len < CMSG_LEN(sizeof(int))) {
      ok = 0;
      continue;
    }
    size_t count = (h->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    for (size_t i = 0; i < count; ++i) {
      int fd;
      memcpy(&fd, (unsigned char *)CMSG_DATA(h) + i * sizeof(int), sizeof fd);
      if (!ok || count != 1 || w->idle_plus_one || fd < 3 || fd == INT_MAX ||
          fcntl(fd, F_SETFD, FD_CLOEXEC)) {
        abort_socket(fd);
        ok = 0;
      } else
        w->idle_plus_one = fd + 1;
    }
  }
  return ok && w->idle_plus_one;
}
#endif
struct service {
  struct endpoint grant;
  unsigned step_ms, connection_ms, maximum, shutdown_ms;
  unsigned concurrency, workers, peer_bytes, buffer_bytes;
#ifdef GRAPHC_TRANSPORT
  void *configuration;
  unsigned handshake_ms, established, peak_established;
  uint64_t handshakes, transport_errors, peer_aborts;
#endif
  int private_state;
  struct state initial;
  struct channel listener;
  int listening, finished, cleanup_failed;
  int64_t generation, shutdown_deadline;
  uint64_t accepted, timeouts, overloads;
  unsigned active, connected, running, cursor, peak_peers, peak_workers;
  size_t retained, peak_bytes;
  struct task *tasks;
  struct worker pool[MAX_WORKERS];
  struct pollfd *polls;
};

static int fail(const char *error) { return gc_report(3, "{\"error\":\"%s\"}\n", error); }

#ifdef GRAPHC_STATE_BYTES
// The immutable launcher seed may be shared until a task commits new contents.
// No ticket, capacity or loan survives a call.
static uint8_t seed[GRAPHC_STATE_BYTES];
static uint64_t seed_size;
static int save_state(uint64_t owner, uint8_t *packed, uint64_t *size) {
  return collection_result(state_type, owner, NULL) &&
         !graphc_export(&arena, state_type->format, owner, packed, GRAPHC_STATE_BYTES,
                        size) &&
         !graphc_release(&arena, owner) && !arena.live;
}
#endif

// A launcher may pipe a private initial state instead of exposing it in argv.
// Consume one bounded JSON value through EOF, before opening any sockets.
static int initial_state(const char *value, int64_t *initial) {
  char *data = NULL;
  if (!strcmp(value, "-")) {
    const size_t limit = MAX_SERVICE_SEED_JSON;
    data = malloc(limit + 1);
    if (!data)
      return 0;
    size_t size = fread(data, 1, limit + 1, stdin);
    if (!feof(stdin) || ferror(stdin) || size > limit || memchr(data, 0, size)) {
      free(data);
      return 0;
    }
    data[size] = 0;
    value = data;
  }
  int valid = read_item(state_type, &value, initial) && !*skip(value);
  free(data);
  return valid;
}

static int options(struct service *s, int argc, char **argv) {
  if (argc % 2 == 0)
    return 0;
  unsigned scope = 0;
  int initialized = 0;
  int64_t initial[64] = {0};
  const struct {
    const char *name;
    unsigned *slot, maximum, fallback;
  } limits[] = {
      {"--step-ms", &s->step_ms, MAX_SERVICE_TIMEOUT_MS, DEFAULT_STEP_MS},
      {"--connection-ms", &s->connection_ms, MAX_SERVICE_TIMEOUT_MS, DEFAULT_CONNECTION_MS},
#ifdef GRAPHC_TRANSPORT
      {"--handshake-ms", &s->handshake_ms, MAX_SERVICE_TIMEOUT_MS, DEFAULT_HANDSHAKE_MS},
#endif
      {"--max-connections", &s->maximum, MAX_CONNECTIONS, 0},
      {"--shutdown-ms", &s->shutdown_ms, MAX_SERVICE_TIMEOUT_MS, DEFAULT_SHUTDOWN_MS},
      {"--concurrency", &s->concurrency, MAX_CONCURRENT_PEERS, 1},
      {"--workers", &s->workers, MAX_WORKERS, 1},
      {"--peer-bytes", &s->peer_bytes, GRAPHC_MAX_INPUT, GRAPHC_MAX_INPUT},
      {"--buffer-bytes", &s->buffer_bytes, MAX_BUFFER_BYTES, DEFAULT_BUFFER_BYTES},
  };
  size_t count = sizeof limits / sizeof limits[0];
  for (int i = 1; i < argc; i += 2) {
    const char *flag = argv[i], *value = argv[i + 1];
    if (!strcmp(flag, "--listen") && !s->grant.length) {
      if (!endpoint(value, &s->grant))
        return 0;
    } else if (!strcmp(flag, "--state") && !initialized) {
#ifdef GRAPHC_STATE_BYTES
      if (graphc_init(&arena, arena_bytes, GRAPHC_MEMORY_BYTES, NULL, 0, NULL, 0, NULL))
        return 0;
#endif
      if (!initial_state(value, initial))
        return 0;
      initialized = 1;
    } else if (!strcmp(flag, "--state-scope") && !scope) {
      if (strcmp(value, "shared") && strcmp(value, "peer"))
        return 0;
      s->private_state = !strcmp(value, "peer");
      scope = 1;
    } else {
      size_t k = 0;
      while (k < count && strcmp(flag, limits[k].name))
        ++k;
      if (k == count || *limits[k].slot ||
          !decimal(value, limits[k].maximum, limits[k].slot) || !*limits[k].slot)
        return 0;
    }
  }
  for (size_t i = 0; i < count; ++i)
    if (!*limits[i].slot)
      *limits[i].slot = limits[i].fallback;
  // Shared state has one writer. Never re-run a step to settle a write conflict.
  if (!s->grant.length || s->workers > s->concurrency ||
      (!s->private_state && s->workers != 1))
    return 0;
#ifdef GRAPHC_STATE_BYTES
  return initialized && save_state((uint64_t)initial[0], seed, &seed_size);
#else
  memcpy(s->initial.words, initial, sizeof initial);
  return valid_item(state_type, initial);
#endif
}

static struct state *state_for(struct service *s, struct task *t) {
  return s->private_state ? &t->state : &s->tasks[0].state;
}

// Only the result and staged output are shared with the parent. Close the
// listener, every peer and other workers' notifications before entering graph
// code. A worker cannot keep a socket alive or modify a sibling's reply.
static _Noreturn void execute_step(struct service *s, struct worker *w) {
  struct task *t = w->task;
  if (s->listener.fd >= 0 && close(s->listener.fd))
    _exit(3);
  for (unsigned i = 1; i <= s->concurrency; ++i)
    if (s->tasks[i].peer.fd >= 0 && close(s->tasks[i].peer.fd))
      _exit(3);
  for (unsigned i = 0; i < s->workers; ++i) {
    struct worker *other = &s->pool[i];
    if (other != w) {
#ifdef GRAPHC_LEASE_POOL
      if (!discard_idle(other))
        _exit(3);
#endif
      if ((other->task && close(other->done)) || munmap(other->reply, sizeof *other->reply))
        _exit(3);
    }
  }
  // The parent enforces the millisecond deadline. Also bound a compute-only
  // step if the supervisor itself is killed during the invocation.
  sigset_t alarms;
  if (sigemptyset(&alarms) || sigaddset(&alarms, SIGALRM) ||
      signal(SIGALRM, SIG_DFL) == SIG_ERR || sigprocmask(SIG_UNBLOCK, &alarms, NULL))
    _exit(3);
  // alarm returns the previous timer, not a status. Fork starts with none.
  alarm(s->step_ms / 1000 + 1);
  int64_t args[64] = {t->event,          s->listener.generation,
                      s->listener.nonce, t->peer.generation,
                      t->peer.nonce,     s->listener.fd < 0 ? 0 : s->grant.port,
                      t->count};
  const struct state *state = state_for(s, t);
#ifndef GRAPHC_STATE_BYTES
  memcpy(args + EVENT_WORDS, state->words, state_type->width * sizeof *args);
#endif
#ifdef GRAPHC_NATIVE_COUNT
#ifdef GRAPHC_LEASE_POOL
  idle_fd = w->idle_plus_one - 1;
#endif
  if (!native_begin())
    _exit(3);
#endif
  struct reply *r = w->reply;
  const uint8_t *input = t->io.data ? t->io.data : (const uint8_t *)"";
#ifdef GRAPHC_MEMORY_BYTES
  if (graphc_init(&arena, arena_bytes, GRAPHC_MEMORY_BYTES, input, t->io.size, r->bytes,
                  sizeof r->bytes, &r->written))
    _exit(3);
#ifdef GRAPHC_STATE_BYTES
  uint64_t owner;
  struct buffer value = state->packed.data ? state->packed : (struct buffer){seed, seed_size};
  if (graphc_import(&arena, state_type->format, value.data, value.size, &owner) ||
      !collection_result(state_type, owner, NULL))
    _exit(3);
  args[EVENT_WORDS] = (int64_t)owner;
#endif
  GRAPHC_ENTRY(args, r->words, input, t->io.size, r->bytes, sizeof r->bytes, &r->written,
               &arena);
#else
  GRAPHC_ENTRY(args, r->words, input, t->io.size, r->bytes, sizeof r->bytes, &r->written);
#endif
#ifdef GRAPHC_NATIVE_COUNT
  native_finish();
#endif
#ifdef GRAPHC_MEMORY_BYTES
#ifdef GRAPHC_STATE_BYTES
  if (!save_state(owner, r->packed, &r->state_bytes))
    _exit(3);
#endif
  if (arena.live)
    _exit(3);
#endif
#ifdef GRAPHC_LEASE_POOL
  if (idle_fd >= 0) {
    int sent = exchange_lease(w, w->done, idle_fd);
    if (close(idle_fd) || !sent)
      _exit(3);
    r->returned = 1;
  }
#endif
  if (close(w->done))
    _exit(3);
  r->complete = 1;
  _exit(0);
}

static int launch(struct service *s, struct task *t, struct worker *w) {
  int64_t now;
  if (!now_ms(&now))
    return fail("clock");
  int completion[2];
#ifdef GRAPHC_LEASE_POOL
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, completion))
    return fail("lease_channel");
#else
  if (pipe(completion))
    return fail("pipe");
#endif
  w->until = now + s->step_ms;
  if (t->peer.fd >= 0)
    w->until = earlier(w->until, t->deadline);
  w->reply->written = 0;
  w->reply->complete = 0;
#ifdef GRAPHC_LEASE_POOL
  w->reply->returned = 0;
#endif
  memset(w->reply->words, 0, sizeof w->reply->words);
  w->pid = fork();
  if (w->pid < 0) {
    abort_socket(completion[0]);
    abort_socket(completion[1]);
    return fail("fork");
  }
  w->task = t;
  if (w->pid == 0) {
    if (close(completion[0]) || fcntl(completion[1], F_SETFD, FD_CLOEXEC))
      _exit(3);
    w->done = completion[1];
    execute_step(s, w);
  }
  // Register before any fallible cleanup so even launch errors are reaped.
  w->done = completion[0];
  w->notified = 0;
  t->phase = RUNNING;
  if (++s->running > s->peak_workers)
    s->peak_workers = s->running;
  if (close(completion[1]))
    return fail("worker_channel");
#ifdef GRAPHC_LEASE_POOL
  if (!discard_idle(w))
    return fail("lease_cleanup");
#endif
  return 0;
}

enum reap_status { STEP_FAILED, STEP_READY, STEP_PENDING };

static enum reap_status reap(struct service *s, struct worker *w, int cancel) {
  int kill_failed = cancel && kill(w->pid, SIGKILL) && errno != ESRCH;
  int code;
  pid_t pid;
  do {
    pid = waitpid(w->pid, &code, cancel && !kill_failed ? 0 : WNOHANG);
  } while (pid < 0 && errno == EINTR);
  // A completion channel can close before the process exits. Never let a
  // live writer stall the supervisor or escape the absolute step deadline.
  if (!cancel && !pid) {
    w->notified = 1;
    return STEP_PENDING;
  }
  if (!cancel && pid < 0 && errno != ECHILD) {
    s->cleanup_failed = 1;
    return reap(s, w, 1);
  }
  if (kill_failed || pid != w->pid)
    s->cleanup_failed = 1;
  int ok = !cancel && pid == w->pid && WIFEXITED(code) && !WEXITSTATUS(code);
  struct reply *r = w->reply;
#ifdef GRAPHC_LEASE_POOL
  if (ok && r->returned && !exchange_lease(w, w->done, -1))
    ok = 0;
#endif
  if (close(w->done))
    s->cleanup_failed = 1;
  w->task = NULL;
  --s->running;
  if (!ok || s->cleanup_failed || r->complete != 1 || r->written > sizeof r->bytes ||
      !valid_item(reply_type, r->words))
    return STEP_FAILED;
#ifdef GRAPHC_STATE_BYTES
  if (r->state_bytes > sizeof r->packed)
    return STEP_FAILED;
#endif
  return STEP_READY;
}

static int valid_action(const struct service *s, const struct task *t,
                        const struct reply *r) {
  const int64_t *a = r->words;
  int64_t kind = a[2], limit = a[3], timeout = a[4];
  int empty = !a[0] && !a[1];
  int listener = matches(&s->listener, a);
  int peer = matches(&t->peer, a);
  if ((kind == ACCEPT || kind == RECEIVE || kind == SEND)
          ? timeout < 1 || timeout > MAX_SERVICE_TIMEOUT_MS
          : timeout != 0)
    return 0;
  if ((kind != SEND && r->written) || (kind != STOP && t->event == SHUTDOWN))
    return 0;
  switch (kind) {
  case BIND:
    return t == s->tasks && empty && !limit && s->listener.fd < 0;
  case LISTEN:
    return t == s->tasks && listener && !s->listening && limit >= 1 && limit <= MAX_BACKLOG;
  case ACCEPT:
    return listener && s->listening && !limit && t->peer.fd < 0;
  case RECEIVE:
    return peer && !t->eof && limit >= 1 && limit <= GRAPHC_MAX_INPUT;
  case SEND:
    return peer && !limit && r->written;
  case CLOSE:
    return !limit &&
           (peer || (listener && t->peer.fd < 0 &&
                     (t == s->tasks ? !s->active
                                    : s->active == 1 && s->tasks[0].phase == ACCEPTING)));
  case STOP:
    return empty && !limit;
  default:
    return 0;
  }
}
