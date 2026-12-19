// Nonblocking TCP scheduler. The parent is the only writer of task slots,
// persistent state and buffer accounting. No socket operation waits on a peer.
static int at_limit(const struct service *s) {
  return s->maximum && s->accepted >= s->maximum;
}

static void ready(struct task *t, enum event_kind event, int64_t count) {
  t->phase = READY;
  t->event = event;
  t->count = count;
}

static void release_buffer(struct service *s, struct buffer *b) {
  s->retained -= b->size;
  free(b->data);
  *b = (struct buffer){0};
}

static void account(struct service *s, size_t bytes) {
  s->retained += bytes;
  if (s->retained > s->peak_bytes)
    s->peak_bytes = s->retained;
}

static void close_peer(struct service *s, struct task *t) {
  if (t->peer.fd >= 0) {
#ifdef GRAPHC_TRANSPORT
    if (t->transport) {
      graphc_transport.close(t->transport);
      t->transport = NULL;
    }
    if (t->established) {
      t->established = 0;
      --s->established;
    }
#endif
    --s->connected;
    if (!retire(&t->peer))
      s->cleanup_failed = 1;
  }
}

static void release_task(struct service *s, struct task *t) {
  close_peer(s, t);
  release_buffer(s, &t->io);
#ifdef GRAPHC_STATE_BYTES
  release_buffer(s, &t->state.packed);
#endif
  t->phase = UNUSED;
  --s->active;
}

static void terminal(struct service *s, struct task *t, enum event_kind event,
                     int64_t count) {
  if (event == TIMEOUT)
    ++s->timeouts;
  if (stopping || at_limit(s)) {
    release_task(s, t);
    return;
  }
  close_peer(s, t);
  release_buffer(s, &t->io);
  ready(t, event, count);
}

static void overflow(struct service *s, struct task *t) {
  ++s->overloads;
  terminal(s, t, DISCONNECTED, 0);
}

// Make space for all retained results before publishing any part of a step.
// A pending send replaces the input snapshot. Scratch arenas and reply maps
// are bounded separately by the worker count and the compiled arena size.
static int commit(struct service *s, struct task *t, const struct reply *r) {
  struct state *state = state_for(s, t);
  size_t total = s->retained;
  if (r->written) {
    if (r->written > s->peer_bytes)
      return 0;
    total = total - t->io.size + r->written;
  }
#ifdef GRAPHC_STATE_BYTES
  total = total - state->packed.size + r->state_bytes;
#endif
  if (total > s->buffer_bytes)
    return 0;
  uint8_t *output = NULL;
  if (r->written) {
    output = malloc(r->written);
    if (!output)
      return 0;
    memcpy(output, r->bytes, r->written);
  }
#ifdef GRAPHC_STATE_BYTES
  uint8_t *packed = malloc(r->state_bytes ? r->state_bytes : 1);
  if (!packed) {
    free(output);
    return 0;
  }
  memcpy(packed, r->packed, r->state_bytes);
  release_buffer(s, &state->packed);
  state->packed = (struct buffer){packed, r->state_bytes};
#else
  memcpy(state->words, r->words + ACTION_WORDS, state_type->width * sizeof *r->words);
#endif
  if (output) {
    release_buffer(s, &t->io);
    t->io = (struct buffer){output, r->written};
  }
  account(s, total - s->retained);
  return 1;
}

#ifdef GRAPHC_TRANSPORT
// A callback may need readiness in either direction. Keep the operation and
// absolute deadline intact across retries, including a write waiting to read.
static int pending_io(struct task *t, int status) {
  if (status != GCTR_READ && status != GCTR_WRITE)
    return 0;
  t->wait = status == GCTR_READ ? POLLIN : POLLOUT;
  return 1;
}

static void transport_failure(struct service *s, int status) {
  if (status == GCTR_ABORTED)
    ++s->peer_aborts;
  else
    ++s->transport_errors;
}

// Do not expose a failed or incomplete handshake to the application. Such
// peers still occupy an admission slot and count towards connection limits.
static void negotiate(struct service *s, struct task *t) {
  int rc = t->transport ? graphc_transport.handshake(t->transport) : GCTR_ERROR;
  if (pending_io(t, rc))
    return;
  if (rc != GCTR_OK) {
    transport_failure(s, rc);
    release_task(s, t);
    return;
  }
  ++s->handshakes;
  if (++s->established > s->peak_established)
    s->peak_established = s->established;
  t->established = 1;
  ready(t, ACCEPTED, 0);
}

static void shutdown_peer(struct service *s, struct task *t) {
  int rc = graphc_transport.shutdown(t->transport);
  if (pending_io(t, rc))
    return;
  if (rc != GCTR_OK && rc != GCTR_EOF) {
    transport_failure(s, rc);
    terminal(s, t, DISCONNECTED, 0);
    return;
  }
  terminal(s, t, CLOSED, 0);
}
#endif

// Signal EOF before draining a bounded tail of an early-rejected upload.
// Draining is itself an asynchronous operation, including the final close.
static void finish_peer(struct service *s, struct task *t, int64_t now) {
#ifdef GRAPHC_TRANSPORT
  t->until = earlier(t->deadline, now + 250);
  t->phase = DRAINING;
  shutdown_peer(s, t);
#else
  if (t->event == SENT && !t->eof) {
    if (shutdown(t->peer.fd, SHUT_WR)) {
      terminal(s, t, DISCONNECTED, 0);
      return;
    }
    t->until = earlier(t->deadline, now + 250);
    t->limit = GRAPHC_MAX_INPUT;
    t->phase = DRAINING;
    return;
  }
  terminal(s, t, CLOSED, 0);
#endif
}

static int dispatch(struct service *s, struct task *t, const int64_t *a, int64_t now) {
  struct task *controller = s->tasks;
  if (a[2] == STOP) {
    s->finished = 1;
    return 0;
  }
  if (stopping && a[2] != SEND) {
    if (t == controller)
      t->phase = UNUSED;
    else
      release_task(s, t);
    return 0;
  }
  switch (a[2]) {
  case BIND:
    if (!bind_grant(&s->listener, &s->grant, &s->generation))
      return fail("bind");
    ready(t, BOUND, 0);
    return 0;
  case LISTEN:
    if (listen(s->listener.fd, (int)a[3]))
      return fail("listen");
    s->listening = 1;
    ready(t, LISTENING, 0);
    if (printf("{\"event\":\"listening\",\"host\":\"%s\",\"port\":%u}\n", s->grant.host,
               s->grant.port) < 0 ||
        !gc_flush(stdout))
      return gc_output_error();
    return 0;
  case ACCEPT:
    // The launcher grants a window of concurrent accepts. Once full, pause
    // both polling and the accept timer until a terminal action frees a slot.
    if (t != controller)
      release_task(s, t);
    if (t == controller || controller->phase == ACCEPTING) {
      controller->phase = ACCEPTING;
      controller->limit = (size_t)a[4];
      if (t == controller || !controller->until)
        controller->until = now + a[4];
    }
    return 0;
  case RECEIVE:
  case SEND:
    t->until = earlier(now + a[4], t->deadline);
    t->count = 0;
    t->limit = (size_t)a[3];
    t->phase = a[2] == SEND ? WRITING : READING;
#ifdef GRAPHC_TRANSPORT
    t->wait = t->phase == READING ? POLLIN : POLLOUT;
#endif
    if (t->phase == READING && t->io.size >= s->peer_bytes)
      overflow(s, t);
    return 0;
  case CLOSE:
    if (t->peer.fd >= 0)
      finish_peer(s, t, now);
    else {
      if (t != controller)
        release_task(s, t);
      if (!retire(&s->listener))
        return fail("listener_cleanup");
      s->listening = 0;
      ready(controller, CLOSED, 0);
    }
    return 0;
  default:
    return fail("service_action");
  }
}

static int complete(struct service *s, struct worker *w, int expired) {
  struct task *t = w->task;
  struct reply *r = w->reply;
  enum reap_status outcome = reap(s, w, expired);
  if (outcome == STEP_PENDING)
    return 0;
  if (s->cleanup_failed)
    return fail("worker_cleanup");
  int64_t now;
  if (!now_ms(&now))
    return fail("clock");
  expired |= now >= w->until;
  int ok = outcome == STEP_READY;
  if (expired || !ok || !valid_action(s, t, r)) {
#ifdef GRAPHC_LEASE_POOL
    if (!discard_idle(w))
      return fail("lease_cleanup");
#endif
    int code = fail(expired ? "step_timeout" : !ok ? "step_failed" : "service_action");
    if (t == s->tasks)
      return code;
    if (t->peer.fd < 0)
      release_task(s, t);
    else
      terminal(s, t, expired ? TIMEOUT : DISCONNECTED, 0);
    return 0;
  }
  if (!commit(s, t, r)) {
#ifdef GRAPHC_LEASE_POOL
    if (!discard_idle(w))
      return fail("lease_cleanup");
#endif
    if (t == s->tasks)
      return fail("buffer_limit");
    if (t->peer.fd < 0) {
      ++s->overloads;
      release_task(s, t);
    } else
      overflow(s, t);
    return 0;
  }
  int result = dispatch(s, t, r->words, now);
#ifdef GRAPHC_LEASE_POOL
  if (result && !discard_idle(w))
    return fail("lease_cleanup");
#endif
  return result;
}

static int admit(struct service *s) {
  struct task *controller = s->tasks;
  // Bound each burst even if clients arrive faster than steps complete.
  for (unsigned i = 1, burst = 0; i <= s->concurrency && burst < 32; ++i) {
    if (stopping || at_limit(s) || s->active == s->concurrency)
      break;
    struct task *t = &s->tasks[i];
    if (t->phase != UNUSED)
      continue;
    int fd = accept(s->listener.fd, NULL, NULL);
    if (fd < 0)
      return retry_io() || errno == ECONNABORTED ? 0 : fail("accept");
    *t = (struct task){.peer.fd = -1, .state = s->initial};
    if (!issue(&t->peer, fd, &s->generation))
      return fail("accept");
    ++burst;
    ++s->accepted;
    ++s->active;
    if (++s->connected > s->peak_peers)
      s->peak_peers = s->connected;
    int64_t now;
    if (!now_ms(&now)) {
      // The slot has a descriptor but is still UNUSED, so the final
      // cleanup pass cannot discover it by phase.
      release_task(s, t);
      return fail("clock");
    }
    controller->until = now + (int64_t)controller->limit;
    t->deadline = now + s->connection_ms;
#ifdef GRAPHC_TRANSPORT
    t->until = earlier(t->deadline, now + s->handshake_ms);
    t->phase = NEGOTIATING;
    t->transport = graphc_transport.open(s->configuration, fd);
    negotiate(s, t);
#else
    ready(t, ACCEPTED, 0);
#endif
  }
  return 0;
}

static void transfer(struct service *s, struct task *t) {
  // At most one bounded transfer per ready socket in a poll round.
  uint8_t chunk[65536];
#ifdef GRAPHC_TRANSPORT
  if (t->phase == NEGOTIATING) {
    negotiate(s, t);
    return;
  }
  if (t->phase == DRAINING) {
    shutdown_peer(s, t);
    return;
  }
#endif
  if (t->phase == WRITING) {
    size_t size = (size_t)earlier(sizeof chunk, t->io.size - (size_t)t->count);
#ifdef GRAPHC_TRANSPORT
    size_t sent = 0;
    int status = graphc_transport.write(t->transport, t->io.data + t->count, size, &sent);
    if (!sent && pending_io(t, status))
      return;
    if (status != GCTR_OK || !sent || sent > size) {
      transport_failure(s, status);
      terminal(s, t, DISCONNECTED, t->count);
      return;
    }
    t->wait = POLLOUT;
    ssize_t n = (ssize_t)sent;
#else
    ssize_t n = send(t->peer.fd, t->io.data + t->count, size, 0);
#endif
    if (n > 0) {
      t->count += n;
      if ((size_t)t->count == t->io.size) {
        release_buffer(s, &t->io);
        ready(t, SENT, t->count);
      }
    } else if (!n || !retry_io())
      terminal(s, t, DISCONNECTED, t->count);
    return;
  }

  size_t size = (size_t)earlier(sizeof chunk, t->limit);
  if (t->phase == READING)
    size = (size_t)earlier(size, s->peer_bytes - t->io.size);
#ifdef GRAPHC_TRANSPORT
  size_t received = 0;
  int status = graphc_transport.read(t->transport, chunk, size, &received);
  if (!received && pending_io(t, status))
    return;
  if (status == GCTR_EOF ? received != 0
                         : (status != GCTR_OK || !received || received > size)) {
    transport_failure(s, status);
    terminal(s, t, DISCONNECTED, 0);
    return;
  }
  ssize_t n = status == GCTR_EOF ? 0 : (ssize_t)received;
#else
  ssize_t n = recv(t->peer.fd, chunk, size, 0);
  if (n < 0 && retry_io())
    return;
  if (t->phase == DRAINING) {
    if (n < 0)
      terminal(s, t, DISCONNECTED, 0);
    else if (!n || !(t->limit -= (size_t)n))
      terminal(s, t, CLOSED, 0);
    return;
  }
  if (n < 0) {
    terminal(s, t, DISCONNECTED, 0);
    return;
  }
#endif
  if (!n) {
    t->eof = 1;
    ready(t, PEER_EOF, 0);
    return;
  }
  if ((size_t)n > s->buffer_bytes - s->retained) {
    overflow(s, t);
    return;
  }
  uint8_t *data = realloc(t->io.data, t->io.size + (size_t)n);
  if (!data) {
    overflow(s, t);
    return;
  }
  memcpy(data + t->io.size, chunk, (size_t)n);
  t->io.data = data;
  t->io.size += (size_t)n;
  account(s, (size_t)n);
  ready(t, RECEIVED, n);
}

// Ready tasks occupy exactly one slot. Rotate across slots so an eager peer
// cannot jump the queue by producing another event immediately.
static int schedule(struct service *s) {
  unsigned worker = 0;
  for (unsigned n = 0; n <= s->concurrency && s->running < s->workers; ++n) {
    struct task *t = &s->tasks[s->cursor];
    s->cursor = (s->cursor + 1) % (s->concurrency + 1);
    if (t->phase != READY)
      continue;
    int64_t now;
    if (!now_ms(&now))
      return fail("clock");
    if (t->peer.fd >= 0 && (++t->steps > MAX_PEER_STEPS || now >= t->deadline)) {
      terminal(s, t, TIMEOUT, 0);
      if (t->phase != READY)
        continue;
    }
    while (s->pool[worker].task)
      ++worker;
    if (launch(s, t, &s->pool[worker]))
      return 3;
  }
  return 0;
}

static int poll_once(struct service *s) {
  struct task *controller = s->tasks;
  int64_t now;
  if (!now_ms(&now))
    return fail("clock");
  // Bound a missed signal between checking the flag and entering poll.
  int64_t next = now + 50;
  if (s->shutdown_deadline)
    next = earlier(next, s->shutdown_deadline);
  struct pollfd *workers = s->polls + s->concurrency + 1;
  for (unsigned i = 0; i < s->workers; ++i) {
    struct worker *w = &s->pool[i];
    workers[i] = (struct pollfd){w->task && !w->notified ? w->done : -1, POLLIN, 0};
    if (w->task) {
      next = earlier(next, w->until);
      if (w->notified)
        next = earlier(next, now + 1);
    }
  }
  int accepting = controller->phase == ACCEPTING && s->active < s->concurrency && !stopping &&
                  !at_limit(s);
  s->polls[0] = (struct pollfd){accepting ? s->listener.fd : -1, POLLIN, 0};
  if (accepting) {
    if (!controller->until)
      controller->until = now + (int64_t)controller->limit;
    next = earlier(next, controller->until);
  } else
    controller->until = 0;
  for (unsigned i = 1; i <= s->concurrency; ++i) {
    struct task *t = &s->tasks[i];
    int io = t->phase == READING || t->phase == DRAINING || t->phase == WRITING;
#ifdef GRAPHC_TRANSPORT
    io |= t->phase == NEGOTIATING;
    s->polls[i] = (struct pollfd){io ? t->peer.fd : -1, t->wait, 0};
    // A previous record can contain more plaintext than the graph requested.
    // Do not wait for another network packet to read already buffered bytes.
    if (t->phase == READING && t->wait == POLLIN) {
      int pending = graphc_transport.pending(t->transport);
      if (pending < 0) {
        transport_failure(s, GCTR_ERROR);
        terminal(s, t, DISCONNECTED, 0);
        s->polls[i].fd = -1;
        next = now;
        continue;
      }
      if (pending) {
        s->polls[i].events = 0;
        next = now;
      }
    }
#else
    s->polls[i] =
        (struct pollfd){io ? t->peer.fd : -1, t->phase == WRITING ? POLLOUT : POLLIN, 0};
#endif
    if (io)
      next = earlier(next, t->until);
    else if (t->phase == READY && t->peer.fd >= 0)
      next = earlier(next, t->deadline);
  }
  if (poll(s->polls, s->concurrency + 1 + s->workers, next > now ? (int)(next - now) : 0) < 0)
    return errno == EINTR ? 0 : fail("poll");
  if (!now_ms(&now))
    return fail("clock");
  if (stopping > 1 || (s->shutdown_deadline && now >= s->shutdown_deadline))
    return 0;

  // Consume the socket snapshot before completing any worker. A worker can
  // free a slot or issue a new action. Old readiness cannot apply to either.
  for (unsigned i = 1; i <= s->concurrency; ++i) {
    struct task *t = &s->tasks[i];
    if (s->polls[i].fd < 0)
      continue;
    if (!now_ms(&now))
      return fail("clock");
    if (now >= t->until) {
      if (t->phase == DRAINING)
        terminal(s, t, TIMEOUT, 0);
      else if (t->phase == NEGOTIATING) {
        ++s->timeouts;
        release_task(s, t);
      } else
        terminal(s, t, TIMEOUT, t->count);
    } else if ((s->polls[i].revents || !s->polls[i].events) &&
               (!stopping || t->phase == WRITING))
      transfer(s, t);
  }
  if (accepting && !stopping) {
    if (!now_ms(&now))
      return fail("clock");
    if (now >= controller->until)
      ready(controller, TIMEOUT, 0);
    else if (s->polls[0].revents && admit(s))
      return 3;
  }
  for (unsigned i = 0; i < s->workers && !s->finished; ++i) {
    struct worker *w = &s->pool[i];
    if (w->task) {
      if (!now_ms(&now))
        return fail("clock");
      int expired = now >= w->until;
      if ((expired || w->notified || workers[i].revents) && complete(s, w, expired))
        return 3;
    }
  }
  return 0;
}

static void cancel_workers(struct service *s) {
  for (unsigned i = 0; i < s->workers; ++i)
    if (s->pool[i].task)
      reap(s, &s->pool[i], 1);
}

static void cancel_waits(struct service *s, int force) {
  if (force)
    cancel_workers(s);
  for (unsigned i = 1; i <= s->concurrency; ++i) {
    struct task *t = &s->tasks[i];
    if (t->phase == UNUSED)
      continue;
    if (!force && (t->phase == WRITING || t->phase == RUNNING ||
                   (t->phase == READY && (t->event == RECEIVED || t->event == PEER_EOF))))
      continue;
    release_task(s, t);
  }
  if (force || s->tasks[0].phase != RUNNING)
    s->tasks[0].phase = UNUSED;
}

static int serve(struct service *s) {
  struct task *controller = s->tasks;
  controller->state = s->initial;
  ready(controller, START, 0);
  while (stopping < 2 && !s->finished && !s->cleanup_failed) {
    int64_t now;
    if (!now_ms(&now))
      return fail("clock");
    if (controller->event != SHUTDOWN) {
      if (stopping) {
        if (!s->shutdown_deadline)
          s->shutdown_deadline = now + s->shutdown_ms;
        cancel_waits(s, now >= s->shutdown_deadline);
      }
      if ((stopping || at_limit(s)) && !s->active && !s->running) {
        if (!retire(&s->listener))
          return fail("listener_cleanup");
        s->shutdown_deadline = 0;
        ready(controller, SHUTDOWN, 0);
      }
    }
    for (unsigned i = 1; i <= s->concurrency; ++i) {
      struct task *t = &s->tasks[i];
      if (t->phase == READY && t->peer.fd >= 0 && now >= t->deadline)
        terminal(s, t, TIMEOUT, 0);
    }
    if (s->cleanup_failed)
      break;
    if (schedule(s) || poll_once(s))
      return 3;
  }
  return 0;
}

static int start_service(struct service *s) {
  struct sigaction action = {0};
  action.sa_handler = cancel_service;
  sigset_t signals;
  if (sigemptyset(&action.sa_mask) || sigaction(SIGINT, &action, NULL) ||
      sigaction(SIGTERM, &action, NULL) || signal(SIGCHLD, SIG_DFL) == SIG_ERR ||
      sigemptyset(&signals) || sigaddset(&signals, SIGINT) || sigaddset(&signals, SIGTERM) ||
      sigprocmask(SIG_UNBLOCK, &signals, NULL))
    return fail("signal");
  // Never reuse a closed diagnostics/result descriptor as a socket.
  if (fcntl(STDOUT_FILENO, F_GETFD) < 0 || fcntl(STDERR_FILENO, F_GETFD) < 0)
    return gc_output_error();
  struct rlimit descriptors;
  unsigned reserve = s->workers + 5;
#ifdef GRAPHC_LEASE_POOL
  reserve += s->workers;
#endif
  if (getrlimit(RLIMIT_NOFILE, &descriptors) ||
      descriptors.rlim_cur < s->concurrency + reserve)
    return fail("descriptor_limit");
  s->tasks = calloc(s->concurrency + 1, sizeof *s->tasks);
  s->polls = calloc(s->concurrency + 1 + s->workers, sizeof *s->polls);
  if (!s->tasks || !s->polls)
    return fail("memory");
  for (unsigned i = 0; i <= s->concurrency; ++i)
    s->tasks[i].peer.fd = -1;
  for (unsigned i = 0; i < s->workers; ++i) {
    struct worker *w = &s->pool[i];
    w->reply = mmap(NULL, sizeof *w->reply, PROT_READ | PROT_WRITE,
                    MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (w->reply == MAP_FAILED)
      return fail("memory");
  }
#ifdef GRAPHC_TRANSPORT
  s->configuration = graphc_transport.configure();
  if (!s->configuration)
    return fail("transport_setup");
#endif
  return serve(s);
}

int main(int argc, char **argv) {
  if (gc_output_setup())
    return 3;
#ifdef GRAPHC_OPTION_COUNT
  if (!authorize_options(&argc, argv))
    return 1;
#endif
#ifdef GRAPHC_NATIVE_COUNT
  if (!authorize_native(&argc, argv))
    return 1;
#endif
  struct service s = {.listener.fd = -1};
  if (!options(&s, argc, argv)) {
    return gc_report(
        1, "{\"error\":\"usage\",\"required\":\"--listen IPv4:PORT or [IPv6]:PORT\","
           "\"optional\":\"--state JSON|- --step-ms N --connection-ms N --max-connections N "
#ifdef GRAPHC_TRANSPORT
           "--handshake-ms N "
#endif
           "--concurrency N --state-scope shared|peer --workers N --peer-bytes N "
           "--buffer-bytes N --shutdown-ms N\"}\n");
  }
  int status = start_service(&s);
  cancel_workers(&s);
  if (s.tasks) {
    for (unsigned i = 1; i <= s.concurrency; ++i)
      if (s.tasks[i].phase != UNUSED)
        release_task(&s, &s.tasks[i]);
#ifdef GRAPHC_STATE_BYTES
    release_buffer(&s, &s.tasks[0].state.packed);
#endif
  }
  if (!retire(&s.listener))
    s.cleanup_failed = 1;
#ifdef GRAPHC_TRANSPORT
  if (s.configuration)
    graphc_transport.destroy(s.configuration);
#endif
  for (unsigned i = 0; i < s.workers; ++i) {
#ifdef GRAPHC_LEASE_POOL
    if (!discard_idle(&s.pool[i]))
      s.cleanup_failed = 1;
#endif
    struct reply *r = s.pool[i].reply;
    if (r && r != MAP_FAILED && munmap(r, sizeof *r))
      s.cleanup_failed = 1;
  }
  free(s.polls);
  free(s.tasks);
  if (!status && s.cleanup_failed)
    return fail("service_cleanup");
  if (!status) {
    if (printf("{\"event\":\"stopped\",\"connections\":%" PRIu64
               ",\"peak_peers\":%u,\"peak_workers\":%u,\"peak_buffer_bytes\":%zu,"
               "\"timeouts\":%" PRIu64 ",\"overloads\":%" PRIu64,
               s.accepted, s.peak_peers, s.peak_workers, s.peak_bytes, s.timeouts,
               s.overloads) < 0)
      return gc_output_error();
#ifdef GRAPHC_TRANSPORT
    if (printf(",\"handshakes\":%" PRIu64
               ",\"peak_established\":%u,\"transport_errors\":%" PRIu64
               ",\"peer_aborts\":%" PRIu64,
               s.handshakes, s.peak_established, s.transport_errors, s.peer_aborts) < 0)
      return gc_output_error();
#endif
    if (fputs("}\n", stdout) == EOF || !gc_flush(stdout))
      return gc_output_error();
  }
  return status;
}
