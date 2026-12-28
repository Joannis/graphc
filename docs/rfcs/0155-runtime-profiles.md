# RFC 0151 — CPU optimization at the session boundary

A trusted launcher selects -O3 (portable CPU) or -Ohost (current host only).
The same MCP edits, checks and executions use that selection. Keep the existing
default and -O2 for compatibility. Never infer deployment CPU features from a
remote agent. The host profile is not a distributable binary contract.

Use a separate native lowering query for bounded ordinary helper expansion.
Read every considered implementation through type_check, retain original guard
sites and depth, and rebuild the same selection for reproduction. Skip the
whole-program object catalog shortcut for these profiles until its change
propagation covers ordinary inline edges. Keep per-query reuse. Baseline MLIR
remains independent for browser and other backends.

Use LLVM's standard O3 pipeline with loop and SLP vectorization. The failure
handler is non-returning under the existing ABI. Keep the first failure and
observable writes. Treat timings as observations only. Existing graph.tune
transactions and verification policy remain authoritative for implementation
selection. No autonomous source changes or execution privileges are granted.
