// Standalone graphc.native bridge. Descriptors and call sites are generated
// from the checked closure. No dynamic symbol lookup or graph-supplied address.
#include <sys/random.h>
#include <unistd.h>

enum native_mode {
  NATIVE_VALUE,
  NATIVE_CREATE,
  NATIVE_BORROW,
  NATIVE_RELEASE,
  NATIVE_RETAIN,
  NATIVE_LEASE,
  NATIVE_DISCARD
};
struct native_operation {
  const GCNativeProvider *provider;
  const GCNativeProviderV2 *provider2;
  const char *library, *version, *name, *resource;
  enum native_mode mode;
  unsigned maximum, input_words, count;
  const struct spec *result;
  const struct spec *params[8];
  uint64_t key[4];
  uint64_t layout;
  unsigned output_kind, output_bytes, input_bytes[8];
  unsigned timeout_ms;
};
struct native_site {
  uint64_t high, low, position;
  unsigned operation;
};
static const struct native_operation native_operations[GRAPHC_NATIVE_COUNT];
static const struct native_site native_sites[GRAPHC_NATIVE_SITES + 1];

static unsigned native_grants[GRAPHC_NATIVE_COUNT];
static unsigned native_calls;
static int native_active;
#ifdef GRAPHC_NATIVE_RECORD
static const char *record_path;
static int probe_stream;
static void record_abort(void);
static void record_args(const struct native_operation *, const GCNativeCallV2 *);
static void record_result(const struct native_operation *, const int64_t *,
                          const GCNativeBuffer *);
#endif

// The link policy limits the available operations. Require an exact, duplicate-
// free runtime allowlist too, including declarations on untaken branches.
static int authorize_native(int *argc, char **argv) {
  int next = 1;
  for (int i = 1; i < *argc; ++i) {
#ifdef GRAPHC_NATIVE_RECORD
    if (!strcmp(argv[i], "--probe-stream")) {
#ifdef GRAPHC_NO_TRANSCRIPT
      goto denied;
#endif
      if (record_path || probe_stream)
        goto denied;
      probe_stream = 1;
      continue;
    }
    if (!strcmp(argv[i], "--record")) {
#ifdef GRAPHC_NO_TRANSCRIPT
      goto denied;
#endif
      if (record_path || probe_stream || ++i == *argc || !*argv[i])
        goto denied;
      record_path = argv[i];
      continue;
    }
#endif
    if (strcmp(argv[i], "--grant")) {
      argv[next++] = argv[i];
      continue;
    }
    if (++i == *argc)
      goto denied;
    unsigned op = 0;
    while (op < GRAPHC_NATIVE_COUNT && strcmp(native_operations[op].name, argv[i]))
      ++op;
    if (op == GRAPHC_NATIVE_COUNT || native_grants[op])
      goto denied;
    native_grants[op] = native_operations[op].maximum;
  }
  *argc = next;
  argv[next] = NULL;
  for (unsigned i = 0; i < GRAPHC_NATIVE_COUNT; ++i) {
    const struct native_operation *op = native_operations + i;
    const GCNativeProvider *p = op->provider;
    const GCNativeProviderV2 *v2 = op->provider2;
    if (!native_grants[i])
      goto denied;
    const char *library = v2 ? v2->library : p->library;
    const char *version = v2 ? v2->version : p->version;
    if ((v2 ? v2->abi != GRAPHC_NATIVE_ABI_V2 || !v2->invoke
            : p->abi != GRAPHC_NATIVE_ABI || !p->invoke) ||
        !library || !version || strcmp(op->library, library) ||
        strcmp(op->version, version)) {
      gc_report(1, "{\"error\":\"native_abi\"}\n");
      return 0;
    }
  }
  return 1;
denied:
  gc_report(
      1,
      "{\"error\":\"capability_denied\",\"required\":\"one --grant NAME per operation\"}\n");
  return 0;
}

struct native_owner {
  GCNativeResource object;
  unsigned references;
};
struct native_handle {
  struct native_owner *owner;
  const struct native_operation *creator;
  int64_t nonce;
};

// Never recycle a generation in this activation. A separate nonce also
// prevents a saved token from addressing a later service step's object.
static struct native_handle native_handles[GRAPHC_NATIVE_CALLS];
static struct native_owner native_owners[GRAPHC_NATIVE_CALLS];
static unsigned native_issued, native_live;

// A command or service activation runs in its own process. This state is
// valid only during the synchronous final destructor of an owned resource.
static int native_releasing, native_failed;
// This can be reached from inside atexit. Never recursively enter exit()
// or rerun a destructor. Dispose of any unpublished command recording.
static _Noreturn void native_release_error(const char *error) {
#ifdef GRAPHC_NATIVE_RECORD
  record_abort();
#endif
  _exit(gc_report(2, "{\"error\":\"%s\"}\n", error));
}

void graphc_native_release_failed(void) {
  if (!native_releasing)
    native_release_error("native_release_protocol");
  native_failed = 1;
}

#ifdef GRAPHC_LEASE_POOL
static int idle_fd = -1, taking_lease, returning_lease;
int graphc_lease_take(void) {
  if (!taking_lease)
    return -1;
  int fd = idle_fd;
  idle_fd = -1;
  return fd;
}
int graphc_lease_offer(int fd) {
  if (!returning_lease || native_failed || idle_fd >= 0 || fd < 3)
    return 0;
  idle_fd = fd;
  return 1;
}
#endif

static int native_destroy(GCNativeResource object) {
#ifdef GRAPHC_LEASE_POOL
  int offered = returning_lease && idle_fd < 0;
#endif
  native_releasing = 1;
  native_failed = 0;
  object.destroy(object.data);
  native_releasing = 0;
#ifdef GRAPHC_LEASE_POOL
  if (native_failed && offered && idle_fd >= 0) {
    // The failed cleanup has already selected the failure arm. Never
    // recycle the possibly unhealthy descriptor or retry a failed close.
    if (close(idle_fd))
      gc_report(2, "{\"error\":\"native_lease_close\"}\n");
    idle_fd = -1;
  }
#endif
  return !native_failed;
}

static int native_drop(struct native_handle *handle) {
  struct native_owner *owner = handle->owner;
  *handle = (struct native_handle){0};
  --native_live;
  return --owner->references || native_destroy(owner->object);
}

static void native_finish(void) {
#ifdef GRAPHC_NATIVE_RECORD
  // Probe success requires explicit graph cleanup. Emergency host cleanup
  // is never a successful lifetime observation.
  int leaked = probe_stream && native_live;
#endif
  int failed = 0;
  native_active = 0;
  while (native_issued) {
    struct native_handle *h = &native_handles[--native_issued];
    if (h->owner && !native_drop(h))
      failed = 1;
  }
  if (failed)
    native_release_error("native_release_failed");
#ifdef GRAPHC_NATIVE_RECORD
  if (leaked)
    _exit(126);
#endif
}

#ifdef GRAPHC_DEADLINE_MS
#include <signal.h>
#include <sys/time.h>
#include <time.h>

// Each standalone command and service child owns its process timer. A
// callback may shorten the remaining deadline, never extend the parent.
static int64_t native_until, callback_until;
static inline int64_t monotonic_us(void) {
  struct timespec now;
  // Reserve enough headroom for every representable millisecond timeout.
  if (clock_gettime(CLOCK_MONOTONIC, &now) || now.tv_sec < 0 || now.tv_nsec < 0 ||
      now.tv_nsec >= 1000000000 ||
      now.tv_sec > (INT64_MAX - (int64_t)UINT32_MAX * 1000 - 999999) / 1000000)
    exit(gc_report(3, "{\"error\":\"clock\"}\n"));
  return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}
static void expired(int sig) {
  (void)sig;
  _exit(124);
}
static void arm_deadline(unsigned ms) {
  int64_t now = monotonic_us();
  if (callback_until && now >= callback_until)
    _exit(124);
  callback_until = ms ? now + (int64_t)ms * 1000 : 0;
  int64_t left =
      (callback_until && callback_until < native_until ? callback_until : native_until) - now;
  if (left <= 0)
    _exit(124);
  struct itimerval timer = {0};
  timer.it_value.tv_sec = left / 1000000;
  timer.it_value.tv_usec = left % 1000000;
  if (setitimer(ITIMER_REAL, &timer, NULL))
    exit(gc_report(3, "{\"error\":\"timer\"}\n"));
}
#else
#define arm_deadline(ms) ((void)0)
#endif

static int native_begin(void) {
#ifdef GRAPHC_DEADLINE_MS
  sigset_t alarms;
  if (sigemptyset(&alarms) || sigaddset(&alarms, SIGALRM) ||
      signal(SIGALRM, expired) == SIG_ERR || sigprocmask(SIG_UNBLOCK, &alarms, NULL))
    return 0;
  native_until = monotonic_us() + (int64_t)GRAPHC_DEADLINE_MS * 1000;
  arm_deadline(0);
#endif
  if (atexit(native_finish))
    return 0;
  native_active = 1;
  return 1;
}

static _Noreturn void native_error(const char *error, const char *name, uint64_t site) {
  exit(gc_report(2, "{\"error\":\"%s\",\"name\":\"%s\",\"site\":%" PRIu64 "}\n", error, name,
                 site));
}

static struct native_handle *native_lookup(const struct native_operation *op,
                                           const int64_t *args, uint64_t site) {
  if (args[0] > 0 && (uint64_t)args[0] <= native_issued) {
    struct native_handle *handle = &native_handles[args[0] - 1];
    if (handle->owner && handle->nonce == args[1] &&
        handle->creator->provider == op->provider &&
        handle->creator->provider2 == op->provider2 &&
        !strcmp(handle->creator->resource, op->resource))
      return handle;
  }
  native_error("native_resource", op->name, site);
}

#ifdef GRAPHC_MEMORY_BYTES
_Static_assert((int)GC_VECTOR == (int)GC_NATIVE_I64 && (int)GC_TEXT == (int)GC_NATIVE_UTF8 &&
                   (int)GC_BYTES == (int)GC_NATIVE_BYTES,
               "external buffer encodings differ");
static uint8_t native_input[GC_NATIVE_MAX_BYTES], native_output[GC_NATIVE_MAX_BYTES];
#endif

static void native_dispatch(uint64_t high, uint64_t low, uint64_t site, uint64_t in,
                            uint64_t out, int64_t *frame, void *memory, uint64_t layout,
                            uint64_t kind) {
  const struct native_site *at = NULL;
  for (unsigned i = 0; i < GRAPHC_NATIVE_SITES; ++i) {
    const struct native_site *p = native_sites + i;
    if (p->high == high && p->low == low && p->position == site) {
      at = p;
      break;
    }
  }
  if (!native_active || !at || !frame)
    native_error("native_site", "", site);
  const struct native_operation *op = &native_operations[at->operation];
  if (in != op->input_words || out != op->result->width || layout != op->layout ||
      kind != op->output_kind || !!memory != !!(layout || kind) ||
      memcmp(frame, op->key, sizeof op->key))
    native_error("native_site", op->name, site);
  int64_t *args = frame + 4;
  int64_t result[64] = {0};
  GCNativeCallV2 call = {
      {op->name, args, in, result, out, NULL, {NULL, NULL}}, op->count, {{0}}, {0}};
#ifdef GRAPHC_MEMORY_BYTES
  uint64_t used = 0;
  if (kind) {
    memset(native_output, 0, op->output_bytes);
    call.output = (GCNativeBuffer){native_output, op->output_bytes, 0, op->output_kind};
  }
#endif
  unsigned offset = 0;
  for (unsigned i = 0; i < op->count; ++i) {
#ifdef GRAPHC_MEMORY_BYTES
    if (op->input_bytes[i]) {
      unsigned encoding = (layout >> (8 * i + 6)) & 3;
      uint64_t size = 0;
      if (op->input_bytes[i] > sizeof native_input - used || offset + 3 > in ||
          ((layout >> (8 * i)) & 63) != offset)
        native_error("native_site", op->name, site);
      int code = graphc_copy_view(memory, encoding, args + offset, native_input + used,
                                  op->input_bytes[i], &size);
      if (code)
        graphc_fail(code, high, low, site);
      call.inputs[i] = (GCNativeSpan){native_input + used, size, encoding};
      memset(args + offset, 0, 3 * sizeof *args);
      used += size;
      offset += 3;
      continue;
    }
#endif
    const struct spec *param = op->params[i];
    if (offset + param->width > in || !valid_item(param, args + offset))
      native_error("native_argument", op->name, site);
    offset += param->width;
  }
  if (offset != in)
    native_error("native_site", op->name, site);
  if (!native_grants[at->operation] || native_calls >= GRAPHC_NATIVE_CALLS)
    native_error("capability_limit", op->name, site);
  --native_grants[at->operation];
  ++native_calls;
  arm_deadline(op->timeout_ms);
#ifdef GRAPHC_NATIVE_RECORD
  record_args(op, &call);
#endif

  if (op->mode == NATIVE_RELEASE || op->mode == NATIVE_DISCARD) {
    struct native_handle *handle = native_lookup(op, args, site);
#ifdef GRAPHC_LEASE_POOL
    returning_lease = op->mode == NATIVE_RELEASE && handle->creator->mode == NATIVE_LEASE;
#endif
    frame[0] = native_drop(handle);
#ifdef GRAPHC_LEASE_POOL
    returning_lease = 0;
#endif
    arm_deadline(0);
#ifdef GRAPHC_NATIVE_RECORD
    record_result(op, frame, NULL);
#endif
    return;
  }
  if (op->mode == NATIVE_BORROW)
    call.base.resource = native_lookup(op, args, site)->owner->object.data;
  int64_t nonce = 0;
  int creating = op->mode == NATIVE_CREATE || op->mode == NATIVE_LEASE;
  if (creating || op->mode == NATIVE_RETAIN) {
    if (native_live >= GRAPHC_NATIVE_RESOURCES)
      native_error("native_resource_limit", op->name, site);
    if (getentropy(&nonce, sizeof nonce))
      native_error("native_resource", op->name, site);
  }
  if (op->mode == NATIVE_RETAIN) {
    struct native_handle *source = native_lookup(op, args, site);
    ++source->owner->references;
    native_handles[native_issued++] =
        (struct native_handle){source->owner, source->creator, nonce};
    ++native_live;
    frame[0] = native_issued;
    frame[1] = nonce;
    arm_deadline(0);
#ifdef GRAPHC_NATIVE_RECORD
    record_result(op, frame, NULL);
#endif
    return;
  }
#ifdef GRAPHC_LEASE_POOL
  taking_lease = op->mode == NATIVE_LEASE;
#endif
  int status =
      op->provider2 ? op->provider2->invoke(&call) : op->provider->invoke(&call.base);
#ifdef GRAPHC_LEASE_POOL
  taking_lease = 0;
#endif
  GCNativeResource object = call.base.created;
  int created = object.data && object.destroy;
  if (status || (creating ? !created : object.data != NULL || object.destroy != NULL)) {
    if (created && !native_destroy(object))
      native_error("native_release_failed", op->name, site);
    native_error("capability_failed", op->name, site);
  }
  if (created) {
    struct native_owner *owner = &native_owners[native_issued];
    *owner = (struct native_owner){object, 1};
    native_handles[native_issued++] = (struct native_handle){owner, op, nonce};
    ++native_live;
    result[0] = native_issued;
    result[1] = nonce;
  }
  // A synchronous clock or timer error invokes the exit handlers. Make
  // transferred ownership visible to cleanup before touching the timer.
  arm_deadline(0);
  if (call.output.capacity != op->output_bytes || call.output.kind != kind ||
      call.output.written > op->output_bytes)
    native_error("capability_response", op->name, site);
#ifdef GRAPHC_MEMORY_BYTES
  if (kind) {
    if (call.output.data != native_output || result[0] ||
        (kind == GC_NATIVE_I64 && call.output.written % 8))
      native_error("capability_response", op->name, site);
    int code = graphc_own_buffer(memory, kind, native_output, call.output.written, frame);
    if (code == GC_UNICODE)
      native_error("capability_response", op->name, site);
    if (code)
      graphc_fail(code, high, low, site);
#ifdef GRAPHC_NATIVE_RECORD
    record_result(op, NULL, &call.output);
#endif
    return;
  }
#endif
  if (call.output.data || !valid_item(op->result, result))
    native_error("capability_response", op->name, site);
#ifdef GRAPHC_NATIVE_RECORD
  record_result(op, result, NULL);
#endif
  memcpy(frame, result, out * sizeof *frame);
}

void graphc_external(uint64_t high, uint64_t low, uint64_t site, uint64_t in, uint64_t out,
                     int64_t *frame) {
  native_dispatch(high, low, site, in, out, frame, NULL, 0, 0);
}

#ifdef GRAPHC_MEMORY_BYTES
void graphc_buffered(uint64_t high, uint64_t low, uint64_t site, uint64_t in, uint64_t out,
                     int64_t *frame, GCMemory *memory, uint64_t layout, uint64_t kind) {
  native_dispatch(high, low, site, in, out, frame, memory, layout, kind);
}
#endif
