// Standalone graphc.native/1 bridge. Descriptors and call sites are generated
// from the checked closure. No dynamic symbol lookup or graph-supplied address.
#include <sys/random.h>
#include <unistd.h>

enum native_mode { NATIVE_VALUE, NATIVE_CREATE, NATIVE_BORROW, NATIVE_RELEASE };
struct native_operation {
  const GCNativeProvider *provider;
  const char *library, *version, *name, *resource;
  enum native_mode mode;
  unsigned maximum, input_words, count;
  const struct spec *result;
  const struct spec *params[8];
  uint64_t key[4];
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

// The link policy limits the available operations. Require an exact, duplicate-
// free runtime allowlist too, including declarations on untaken branches.
static int authorize_native(int *argc, char **argv) {
  int next = 1;
  for (int i = 1; i < *argc; ++i) {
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
    if (!native_grants[i])
      goto denied;
    if (p->abi != GRAPHC_NATIVE_ABI || !p->library || !p->version || !p->invoke ||
        strcmp(op->library, p->library) || strcmp(op->version, p->version)) {
      fputs("{\"error\":\"native_abi\"}\n", stderr);
      return 0;
    }
  }
  return 1;
denied:
  fputs("{\"error\":\"capability_denied\",\"required\":\"one --grant NAME per operation\"}\n",
        stderr);
  return 0;
}

struct native_handle {
  GCNativeResource object;
  const struct native_operation *creator;
  int64_t nonce;
};

// Never recycle a generation in this activation. A separate nonce also
// prevents a saved token from addressing a later service step's object.
static struct native_handle native_handles[GRAPHC_NATIVE_CALLS];
static unsigned native_issued, native_live;

static void native_drop(struct native_handle *handle) {
  GCNativeResource object = handle->object;
  *handle = (struct native_handle){0};
  --native_live;
  object.destroy(object.data);
}

static void native_finish(void) {
  native_active = 0;
  while (native_issued) {
    struct native_handle *h = &native_handles[--native_issued];
    if (h->object.data)
      native_drop(h);
  }
}

static int native_begin(void) {
  if (atexit(native_finish))
    return 0;
  native_active = 1;
  return 1;
}

static _Noreturn void native_error(const char *error, const char *name, uint64_t site) {
  fprintf(stderr, "{\"error\":\"%s\",\"name\":\"%s\",\"site\":%" PRIu64 "}\n", error, name,
          site);
  exit(2);
}

static struct native_handle *native_lookup(const struct native_operation *op,
                                           const int64_t *args, uint64_t site) {
  if (args[0] > 0 && (uint64_t)args[0] <= native_issued) {
    struct native_handle *handle = &native_handles[args[0] - 1];
    if (handle->object.data && handle->nonce == args[1] &&
        handle->creator->provider == op->provider &&
        !strcmp(handle->creator->resource, op->resource))
      return handle;
  }
  native_error("native_resource", op->name, site);
}

void graphc_external(uint64_t high, uint64_t low, uint64_t site, uint64_t in, uint64_t out,
                     int64_t *frame) {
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
  if (in != op->input_words || out != op->result->width ||
      memcmp(frame, op->key, sizeof op->key))
    native_error("native_site", op->name, site);
  const int64_t *args = frame + 4;
  unsigned offset = 0;
  for (unsigned i = 0; i < op->count; ++i) {
    const struct spec *param = op->params[i];
    if (!valid_item(param, args + offset))
      native_error("native_argument", op->name, site);
    offset += param->width;
  }
  if (!native_grants[at->operation] || native_calls >= GRAPHC_NATIVE_CALLS)
    native_error("capability_limit", op->name, site);
  --native_grants[at->operation];
  ++native_calls;

  int64_t result[64] = {0};
  GCNativeCall call = {op->name, args, in, result, out, NULL, {NULL, NULL}};
  if (op->mode == NATIVE_RELEASE) {
    native_drop(native_lookup(op, args, site));
    frame[0] = 1;
    return;
  }
  if (op->mode == NATIVE_BORROW)
    call.resource = native_lookup(op, args, site)->object.data;
  int64_t nonce = 0;
  if (op->mode == NATIVE_CREATE) {
    if (native_live >= GRAPHC_NATIVE_RESOURCES)
      native_error("native_resource_limit", op->name, site);
    if (getentropy(&nonce, sizeof nonce))
      native_error("native_resource", op->name, site);
  }
  int status = op->provider->invoke(&call);
  int created = call.created.data && call.created.destroy;
  if (status || (op->mode == NATIVE_CREATE
                     ? !created
                     : call.created.data != NULL || call.created.destroy != NULL)) {
    if (created)
      call.created.destroy(call.created.data);
    native_error("capability_failed", op->name, site);
  }
  if (created) {
    native_handles[native_issued++] = (struct native_handle){call.created, op, nonce};
    ++native_live;
    result[0] = native_issued;
    result[1] = nonce;
  }
  if (!valid_item(op->result, result))
    native_error("capability_response", op->name, site);
  memcpy(frame, result, out * sizeof *frame);
}
