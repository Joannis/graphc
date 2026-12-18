// Trusted host adapter ABI for standalone GraphC commands and service steps.
// The graph never supplies a C symbol, pointer, adapter path or linker option.
#ifndef GRAPHC_NATIVE_BINDING_H
#define GRAPHC_NATIVE_BINDING_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GRAPHC_NATIVE_ABI 1

typedef struct {
  void *data;
  void (*destroy)(void *);
} GCNativeResource;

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

#ifdef __cplusplus
}
#endif
#endif
