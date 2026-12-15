# RFC 0003 — Persistent red-green evaluation

Accepted. Schema 2 adds an append-only query table to schema 1 with an atomic migration.
Results are opaque blobs. Query identity is the `query` digest of the canonical array
`[1, name, implementation_version, UUID, parameters, environment]`. The environment must
contain all relevant external inputs including toolchain versions and options. A snapshot
number would invalidate unrelated work, so it is absent from the key.

A body can inspect semantic payloads and typed dependencies, a local projection, existence
or a resolved SCC fingerprint. It can also request a child result. These are tracked
reads. No metadata or mutable database handles are exposed by the context. Even a failed
node lookup records absence. Exceptions never create a cache record. A caught child error
or an explicit `nonReusable()` marks the entire consuming path non-reusable. The C++ query
author is trusted to declare environmental reads and change the version when logic changes.

Store the ordered read trace in canonical encoding and its `inputs` digest separately
from the output `blob` digest. The `query-record` checksum covers concatenated lowercase
hex query, input and output digests. Execution duration is diagnostic data. A checksum
does not authenticate a worker. SQLite files must come from a trusted local store.

## Evaluation

1. Reuse an in-memory result only for the engine's immutable snapshot.
2. Consider persisted candidates for the query identity, newest first. Historical
   candidates cover reverts and branch switches.
3. Replay each trace in order, stopping at a changed input. Validate child queries
   recursively, comparing the child's **output** to the old observation. This keeps
   downstream consumers valid across changes that produce the same result.
4. On a miss run the body, compare output digests, and record its actual reads and blob
   atomically. Refuse differing outputs for identical inputs detected in a concurrent write.
5. Reject recursion between active queries or nesting beyond 128. Graph recursion uses
   `resolved()` or explicit group analysis. Query recursion has no implicit fixed point.

Use a separate engine per snapshot. Disabled mode bypasses both reads and writes of
query results, including within a single call tree. Statistics distinguish executions,
persistent reuse, in-memory hits, trace validations and unchanged recomputations.
Query records have no eviction policy yet. Long histories may require multiple trace
validations. There is no global cross-engine single-flight guarantee.
