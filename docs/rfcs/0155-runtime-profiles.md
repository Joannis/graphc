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

## Selection and evidence

- Profiles 3 and 4 identify portable and host CPU compilation respectively.
  Host features are collected in deterministic key order, bound alongside CPU
  and triple, and rejected for foreign triples. Existing levels 0 and 2 keep
  their policies. The MLIR recipe advances to 13 and the object recipe to 7.
- Import at most two levels with at most four call sites per level per body,
  limiting each imported body to 32 KiB and 768 result slots. Skip task groups,
  memory operations, capabilities, looping callees and recursive expansion.
  Preserve argument order, call depth and guard identities. Browser and device
  compilation do not use the CPU runtime query.
- Fuse arrays of 2–16 simple emits from literals, parameters or locals, using
  one capacity test and one cursor update on success. Failures take the
  original scalar path, including any earlier successful writes.
- graph.describe topic policy adds cpu and runtime_profile. An id-only
  graph.tune request takes up to 64 direct pure test argument rows in the
  existing obligation order and alternates them across two windows. At least
  two are required. No test result or observed latency implies equivalence.
  A revision pin remains necessary after adoption. Explicit windows, replay
  and rollback remain supported. The optimization can be declined or fail
  validation. Timing is never an implicit mutation of the graph.
