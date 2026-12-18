// Operator-supplied paths for trusted linked providers. No ambient fallback.
#ifndef GRAPHC_NATIVE_OPTIONS_H
#define GRAPHC_NATIVE_OPTIONS_H

#ifdef __cplusplus
extern "C" {
#endif

// Return the absolute path granted by --option NAME PATH, or NULL if the
// option is absent. Only names declared by a linked contract are accepted.
// The path belongs to the host. A provider must never return it to the graph.
const char *graphc_native_option(const char *name);

#ifdef __cplusplus
}
#endif
#endif
