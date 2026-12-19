// Trusted host adapter ABI for standalone GraphC commands and service steps.
// The graph never supplies a C symbol, pointer, adapter path or linker option.
#ifndef GRAPHC_NATIVE_BINDING_H
#define GRAPHC_NATIVE_BINDING_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GRAPHC_NATIVE_ABI 1
#define GRAPHC_NATIVE_ABI_V2 2

typedef struct {
  void *data;
  void (*destroy)(void *);
} GCNativeResource;

// A destructor reports a failed release synchronously before returning.
// The token stays consumed. Explicit release returns false. Emergency cleanup
// fails the activation and a descriptor offered for pooling is discarded.
// Existing destructors without this hook are trusted to complete successfully.
void graphc_native_release_failed(void);

// Only available to a service linked with an explicit lease protocol.
// During a lease creator callback, take the worker's idle descriptor or
// receive -1. In the destructor, offer a reset descriptor for reuse. Return
// value 1 transfers ownership to the host. Otherwise the adapter must close
// it. Discard, trap and automatic teardown always refuse the transfer.
int graphc_lease_take(void);
int graphc_lease_offer(int descriptor);

typedef struct {
  const char *name;
  // Canonical inline frame words in declared parameter order. A borrowed
  // handle occupies the first two words. Use resource to access its object.
  const int64_t *arguments;
  uint64_t input_words;
  int64_t *result;
  uint64_t output_words;
  void *resource;
  // Only for creation. Transfer a non-null owned resource and destructor.
  // The host creates the result token. Never write an address to result.
  GCNativeResource created;
} GCNativeCall;

// Define one symbol graphc_native_ID per operator-selected adapter. Return
// zero on success, nonzero to abort. A domain error can be a typed result.
// All pointers except a transferred resource expire when invoke returns.
typedef struct {
  uint32_t abi;
  const char *library;
  const char *version;
  int (*invoke)(GCNativeCall *call);
} GCNativeProvider;

// graphc.native/2. All sizes and bounds are in bytes. UTF-8 has no implicit
// terminator. I64 lanes are big-endian two's complement. The host owns the
// transfer buffers. A provider must never retain any of these pointers.
enum {
  GC_NATIVE_INLINE = 0,
  GC_NATIVE_I64 = 1,
  GC_NATIVE_UTF8 = 2,
  GC_NATIVE_BYTES = 3,
  GC_NATIVE_MAX_BYTES = 65536
};

typedef struct {
  const uint8_t *data;
  uint64_t size;
  unsigned kind;
} GCNativeSpan;

typedef struct {
  uint8_t *data;
  uint64_t capacity;
  uint64_t written;
  unsigned kind;
} GCNativeBuffer;

typedef struct {
  // The v1 prefix retains its value and resource conventions. A view has
  // three zero words here. A buffer result has one reserved zero word.
  GCNativeCall base;
  uint64_t count;
  GCNativeSpan inputs[8]; // indexed by parameter, including inline values
  GCNativeBuffer output;  // write at most capacity bytes and set written
} GCNativeCallV2;

// Define graphc_native_2_ID. Keeping distinct symbols prevents accidental
// linkage of a v1 callback under a v2 contract.
typedef struct {
  uint32_t abi;
  const char *library;
  const char *version;
  int (*invoke)(GCNativeCallV2 *call);
} GCNativeProviderV2;

#ifdef __cplusplus
}
#endif
#endif
