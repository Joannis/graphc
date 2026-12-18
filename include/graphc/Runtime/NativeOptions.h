// Operator-supplied values for trusted linked providers. No ambient fallback.
#ifndef GRAPHC_NATIVE_OPTIONS_H
#define GRAPHC_NATIVE_OPTIONS_H

#ifdef __cplusplus
extern "C" {
#endif

// Return the value granted by --option NAME VALUE, or NULL if absent.
// Plain labels always require an absolute path. A typed option requires
// its specific environment name, hostname, numeric address or port.
// The host owns the string. A provider must never return it to the graph.
const char *graphc_native_option(const char *name);

#ifdef __cplusplus
}
#endif
#endif
