# RFC 0160 — Revision-bound verification stages

Use `graph.verify_stage` with `stage`, `revision` (the semantic digest), and
exactly one of `snapshot` (an immutable commit number) or `tx`. Use the
`snapshot` digest reported by `graph.search` or an edit reply. A matching
view returns `pending` until the caller supplies `run: true`. A digest
mismatch returns `stale` before running checks. Observation identities require
completed checks. An expired transaction returns a transaction diagnostic.

| Stage | What runs |
| --- | --- |
| `structural` | Type, layout or constant validation of the named `id` |
| `affected` | Structural checks and executable tests reached through reverse dependencies of `id`; at most 256 traversed nodes |
| `integration` | Snapshot-wide checks under the launch policy |
| `adversarial` | Up to four detached mutations and one suggested regression for local function `id` |
| `release` | An immutable snapshot under both the launch policy and the built-in release requirements |

Affected checks exercise existing tests through the normal verification
worker. The stage reports how many tests covered the selected closure, which
can be zero. Whole-graph integration and release apply their coverage
requirements. Adversarial reports include candidate counts, coverage gaps and
comparison results for the bounded search.

`executed` and `reused` describe the work of the current request, based on
ordinary query statistics and worker events. `failed` includes diagnostics
or failing observations. MCP cancels negotiated tasks and suppresses replies
for cancellation notifications. Compile and solver calls can finish their
bounded work before a cancellation checkpoint. Cancellation propagates to
isolated test workers. Completed cache entries remain ordinary validated
evidence. The build-stamped test recipe changes with worker supervision source
and invalidates previous observations without a store migration.
On macOS AddressSanitizer builds, the ordered MCP worker reserves 16 MiB of
stack for recursive checks. Its stop token and queue drain behavior match the
ordinary worker. `graph-runner` isolates native execution from MCP dispatch.

An observation identifies the stage, full snapshot digest, optional subject,
and launch/effective verification environment. Publication selects and checks
its own policy against its own snapshot. `graph.commit` and
`graph.release_plan` always run those checks, regardless of earlier stages.

Verification reuses the existing persistent object and evidence queries and
keeps native code in standalone workers. Test cases in the same suite share
one worker link with fresh per-case arenas. The CLI `native_archive` query
caches deterministic LLVM archive bytes for `graphc build --library`. Its
recipe version, target and compiler identity (including CPU profile), policy
selection, interface-pin bytes and ordered object digests determine reuse.
The compiled objects and any required verification are checked before archive
lookup. Limit the cached bytes to 16 MiB. The `archive_executions` and
`archive_reused` counters describe assembly of the archive itself. Publish
the output directory through the existing exclusive creation path.

A persistent linked worker or an external C executable-link cache would
also need identities for the selected host linker, SDK and runtime support and
an isolation review. Archive caching stores the bytes of the existing native
archive format.

Clients that need to roll back can stop calling the new tool. Existing MCP
schemas and verification, cache and graph store formats stay compatible.
