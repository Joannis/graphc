// graphc.service/1 standalone supervisor. This follows the typed frame adapter
// and TCP transport in the generated driver. The parent never enters graph code.
#include <sys/mman.h>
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
#ifdef GRAPHC_STATE_BYTES
  uint64_t state_bytes;
  uint8_t packed[GRAPHC_STATE_BYTES];
#endif
  uint8_t bytes[GRAPHC_MAX_OUTPUT];
};
struct service {
  struct endpoint grant;
  unsigned step_ms, connection_ms, maximum;
  struct channel listener, peer;
  int listening, eof;
  int64_t generation, deadline;
  uint64_t accepted;
  unsigned steps;
  enum event_kind event;
  int64_t count, state[64];
  size_t used;
  struct reply *reply;
};
static uint8_t input[GRAPHC_MAX_INPUT];

#ifdef GRAPHC_STATE_BYTES
// Preserve checked values only. Tickets, capacity, transient loans and the
// allocation counters of a previous step cannot enter the next invocation.
static uint8_t committed[GRAPHC_STATE_BYTES];
static uint64_t committed_size;
static int save_state(uint64_t owner, uint8_t *packed, uint64_t *size) {
  return collection_result(state_type, owner, 0) &&
         !graphc_export(&arena, state_type->format, owner, packed, GRAPHC_STATE_BYTES,
                        size) &&
         !graphc_release(&arena, owner) && !arena.live;
}
#endif

static int options(struct service *s, int argc, char **argv) {
  int initialized = 0;
  if (argc % 2 == 0)
    return 0;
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
      if (!read_item(state_type, &value, s->state) || *skip(value))
        return 0;
      initialized = 1;
    } else if (!strcmp(flag, "--step-ms") && !s->step_ms) {
      if (!decimal(value, MAX_SERVICE_TIMEOUT_MS, &s->step_ms) || !s->step_ms)
        return 0;
    } else if (!strcmp(flag, "--connection-ms") && !s->connection_ms) {
      if (!decimal(value, MAX_SERVICE_TIMEOUT_MS, &s->connection_ms) || !s->connection_ms)
        return 0;
    } else if (!strcmp(flag, "--max-connections") && !s->maximum) {
      if (!decimal(value, MAX_CONNECTIONS, &s->maximum) || !s->maximum)
        return 0;
    } else
      return 0;
  }
  if (!s->step_ms)
    s->step_ms = DEFAULT_STEP_MS;
  if (!s->connection_ms)
    s->connection_ms = DEFAULT_CONNECTION_MS;
#ifdef GRAPHC_STATE_BYTES
  return s->grant.length && initialized &&
         save_state((uint64_t)s->state[0], committed, &committed_size);
#else
  return s->grant.length && valid_item(state_type, s->state);
#endif
}

static void drop_peer(struct service *s, enum event_kind event) {
  if (event == CLOSED && s->event == SENT && !s->eof)
    finish_send(s->peer.fd, s->deadline);
  retire(&s->peer);
  s->used = 0;
  s->eof = 0;
  s->event = event;
}

// The child owns private input and arena pages. Only the result and staged
// output are shared. Its pipe end closes at process exit, including a guard.
static _Noreturn void execute_step(struct service *s) {
  if (s->listener.fd >= 0)
    close(s->listener.fd);
  if (s->peer.fd >= 0)
    close(s->peer.fd);
  // The parent enforces the millisecond deadline. Bound the child even if
  // the supervisor itself is killed during a compute-only step.
  sigset_t alarms;
  sigemptyset(&alarms);
  sigaddset(&alarms, SIGALRM);
  if (signal(SIGALRM, SIG_DFL) == SIG_ERR || sigprocmask(SIG_UNBLOCK, &alarms, NULL))
    _exit(3);
  alarm(s->step_ms / 1000 + 1);
  int64_t args[64] = {s->event,          s->listener.generation,
                      s->listener.nonce, s->peer.generation,
                      s->peer.nonce,     s->listener.fd < 0 ? 0 : s->grant.port,
                      s->count};
#ifndef GRAPHC_STATE_BYTES
  memcpy(args + EVENT_WORDS, s->state, state_type->width * sizeof *args);
#endif
  struct reply *r = s->reply;
#ifdef GRAPHC_MEMORY_BYTES
  if (graphc_init(&arena, arena_bytes, GRAPHC_MEMORY_BYTES, input, s->used, r->bytes,
                  sizeof r->bytes, &r->written))
    _exit(3);
#ifdef GRAPHC_STATE_BYTES
  uint64_t owner;
  if (graphc_import(&arena, state_type->format, committed, committed_size, &owner) ||
      !collection_result(state_type, owner, 0))
    _exit(3);
  args[EVENT_WORDS] = (int64_t)owner;
#endif
  GRAPHC_ENTRY(args, r->words, input, s->used, r->bytes, sizeof r->bytes, &r->written,
               &arena);
#ifdef GRAPHC_STATE_BYTES
  if (!save_state(owner, r->packed, &r->state_bytes))
    _exit(3);
#endif
  if (arena.live)
    _exit(3);
#else
  GRAPHC_ENTRY(args, r->words, input, s->used, r->bytes, sizeof r->bytes, &r->written);
#endif
  r->complete = 1;
  _exit(0);
}

static enum io_status step(struct service *s) {
  int64_t deadline = now_ms() + s->step_ms;
  if (s->peer.fd >= 0)
    deadline = earlier(deadline, s->deadline);
  int completion[2];
  if (pipe(completion))
    return IO_FAILED;
  // Do not re-publish a previous reply after an early return or worker failure.
  s->reply->written = 0;
  s->reply->complete = 0;
  memset(s->reply->words, 0, sizeof s->reply->words);
  pid_t pid = fork();
  if (pid == 0) {
    close(completion[0]);
    execute_step(s);
  }
  close(completion[1]);
  if (pid < 0) {
    close(completion[0]);
    return IO_FAILED;
  }
  enum io_status status = wait_for(completion[0], POLLIN, deadline, 1);
  close(completion[0]);
  if (status != IO_READY)
    kill(pid, SIGKILL);
  int code;
  pid_t child;
  do {
    child = waitpid(pid, &code, 0);
  } while (child < 0 && errno == EINTR);
  if (child != pid)
    return IO_FAILED;
  if (status != IO_READY)
    return status;
  if (now_ms() >= deadline)
    return IO_TIMEOUT;
  if (!WIFEXITED(code) || WEXITSTATUS(code) || s->reply->complete != 1 ||
      s->reply->written > sizeof s->reply->bytes || !valid_item(reply_type, s->reply->words))
    return IO_FAILED;
#ifdef GRAPHC_STATE_BYTES
  if (s->reply->state_bytes > sizeof s->reply->packed)
    return IO_FAILED;
#endif
  return IO_READY;
}

static int valid_action(const struct service *s) {
  const int64_t *a = s->reply->words;
  int64_t kind = a[2], limit = a[3], timeout = a[4];
  int empty = !a[0] && !a[1];
  int listener = matches(&s->listener, a);
  int peer = matches(&s->peer, a);
  if ((kind == ACCEPT || kind == RECEIVE || kind == SEND)
          ? timeout < 1 || timeout > MAX_SERVICE_TIMEOUT_MS
          : timeout != 0)
    return 0;
  if ((kind != SEND && s->reply->written) || (kind != STOP && s->event == SHUTDOWN))
    return 0;
  switch (kind) {
  case BIND:
    return empty && !limit && s->listener.fd < 0;
  case LISTEN:
    return listener && !s->listening && limit >= 1 && limit <= MAX_BACKLOG;
  case ACCEPT:
    return listener && s->listening && !limit && s->peer.fd < 0;
  case RECEIVE:
    return peer && !s->eof && limit >= 1 && limit <= GRAPHC_MAX_INPUT;
  case SEND:
    return peer && !limit && s->reply->written;
  case CLOSE:
    return !limit && (peer || (listener && s->peer.fd < 0));
  case STOP:
    return empty && !limit;
  default:
    return 0;
  }
}

static int fail(const char *error) {
  fprintf(stderr, "{\"error\":\"%s\"}\n", error);
  return 3;
}

static int dispatch(struct service *s) {
  const int64_t *a = s->reply->words;
  int64_t deadline = now_ms() + a[4];
  if (s->peer.fd >= 0)
    deadline = earlier(deadline, s->deadline);
  enum io_status status;
  s->count = 0;
  switch (a[2]) {
  case BIND:
    if (!bind_grant(&s->listener, &s->grant, &s->generation))
      return fail("bind");
    s->event = BOUND;
    return 0;
  case LISTEN:
    if (listen(s->listener.fd, (int)a[3]))
      return fail("listen");
    s->listening = 1;
    s->event = LISTENING;
    printf("{\"event\":\"listening\",\"host\":\"%s\",\"port\":%u}\n", s->grant.host,
           s->grant.port);
    return fflush(stdout) == EOF || ferror(stdout) ? fail("output") : 0;
  case ACCEPT:
    status = accept_peer(s->listener.fd, deadline, &s->peer, &s->generation);
    if (status == IO_FAILED)
      return fail("accept");
    if (status == IO_READY) {
      s->accepted++;
      s->deadline = now_ms() + s->connection_ms;
      s->steps = 0;
      s->event = ACCEPTED;
      return 0;
    }
    break;
  case RECEIVE: {
    size_t n = (size_t)earlier(a[3], sizeof input - s->used);
    if (!n) {
      drop_peer(s, DISCONNECTED);
      return 0;
    }
    status = receive_some(s->peer.fd, deadline, input + s->used, n, &s->count);
    if (status == IO_READY || status == IO_EOF) {
      s->used += s->count;
      s->eof = status == IO_EOF;
      s->event = s->eof ? PEER_EOF : RECEIVED;
      return 0;
    }
    break;
  }
  case SEND:
    status = send_all(s->peer.fd, deadline, s->reply->bytes, s->reply->written, &s->count);
    if (status == IO_READY) {
      s->used = 0;
      s->event = SENT;
      return 0;
    }
    break;
  case CLOSE:
    if (s->peer.fd >= 0)
      drop_peer(s, CLOSED);
    else {
      retire(&s->listener);
      s->listening = 0;
      s->event = CLOSED;
    }
    return 0;
  default:
    return fail("service_action");
  }
  // An unsuccessful write may have sent a prefix. Never retry it on another peer.
  drop_peer(s, status == IO_TIMEOUT ? TIMEOUT : DISCONNECTED);
  return 0;
}

static int serve(struct service *s) {
  for (;;) {
    if (stopping > 1)
      return 0;
    if (stopping || (s->maximum && s->accepted >= s->maximum && s->peer.fd < 0)) {
      drop_peer(s, SHUTDOWN);
      retire(&s->listener);
      s->count = 0;
    }
    if (s->peer.fd >= 0 && (++s->steps > MAX_PEER_STEPS || now_ms() >= s->deadline)) {
      drop_peer(s, TIMEOUT);
      s->count = 0;
      continue;
    }
    enum io_status status = step(s);
    if (status == IO_CANCELLED)
      return 0;
    if (status != IO_READY || !valid_action(s)) {
      int code = fail(status == IO_TIMEOUT  ? "step_timeout"
                      : status == IO_FAILED ? "step_failed"
                                            : "service_action");
      if (s->peer.fd < 0)
        return code;
      drop_peer(s, status == IO_TIMEOUT ? TIMEOUT : DISCONNECTED);
      s->count = 0;
      continue;
    }
    // A validated step commits before I/O. Only a later event reports its outcome.
    const int64_t *a = s->reply->words;
#ifdef GRAPHC_STATE_BYTES
    committed_size = s->reply->state_bytes;
    memcpy(committed, s->reply->packed, committed_size);
#else
    memcpy(s->state, a + ACTION_WORDS, state_type->width * sizeof *a);
#endif
    if (a[2] == STOP)
      return 0;
    if (stopping && a[2] != SEND)
      continue;
    int error = dispatch(s);
    if (error)
      return error;
  }
}

int main(int argc, char **argv) {
  struct service s = {.listener.fd = -1, .peer.fd = -1};
  if (!options(&s, argc, argv)) {
    fputs(
        "{\"error\":\"usage\",\"required\":\"--listen IPv4:PORT or [IPv6]:PORT\","
        "\"optional\":\"--state JSON --step-ms N --connection-ms N --max-connections N\"}\n",
        stderr);
    return 1;
  }
  struct sigaction action = {0};
  sigemptyset(&action.sa_mask);
  action.sa_handler = cancel_service;
  if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
      signal(SIGPIPE, SIG_IGN) == SIG_ERR || signal(SIGCHLD, SIG_DFL) == SIG_ERR)
    return fail("signal");
  s.reply =
      mmap(NULL, sizeof *s.reply, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (s.reply == MAP_FAILED)
    return fail("memory");
  int status = serve(&s);
  retire(&s.peer);
  retire(&s.listener);
  munmap(s.reply, sizeof *s.reply);
  if (!status) {
    printf("{\"event\":\"stopped\",\"connections\":%" PRIu64 "}\n", s.accepted);
    if (fflush(stdout) == EOF || ferror(stdout))
      return fail("output");
  }
  return status;
}
