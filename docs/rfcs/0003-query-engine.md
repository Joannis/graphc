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
5. Reject recursion between active queries or nesting beyond 264. The limit leaves
   room for a proof, the full 256-contract call path and type checking. Graph recursion
   uses `resolved()` or explicit group analysis. Query recursion has no implicit fixed point.

Use a separate engine per snapshot. Disabled mode bypasses both reads and writes of
query results, including within a single call tree. Statistics distinguish executions,
persistent reuse, in-memory hits, trace validations and unchanged recomputations.
Query records have no eviction policy yet. Long histories may require multiple trace
validations. There is no global cross-engine single-flight guarantee.

## Bounded parallel evaluation

`Engine::runMany` accepts ordered requests and 1–16 workers. A synchronous batch returns
one outcome per input in that order. Accessing a failed outcome rethrows its own exception.
Use one driver per caller. Parallel workers request a 16 MiB stack from pthreads to
handle the maximum built-in call path even in instrumented builds. Single requests
and serial batches run on the calling thread. Native embedders should give it a
comparable stack. Each worker uses private statistics and a copy of the frozen
definitions. Query authors must synchronize mutable captures. GraphC's built-in
queries use isolated compiler and solver contexts and separate execution processes.

The batch shares its driver's memo table. One worker owns a missing query identity until
it finishes. Followers use its reusable result or retry after a failure or non-reusable
observation. Each blocked worker records the key it awaits. Following the current owners
under the same lock detects cross-thread cycles before waiting. A disabled cache skips
coalescing, including for duplicate requests. A batch cannot nest inside a query.
Statistics merge after joining the worker threads. Execution order is not a semantic input.

A child error during validation can change its parent's control flow. On an exception
or a non-reusable observation, stop probing historical candidates and re-evaluate the
parent. Forward the observation once, to the first matching request in that invocation
of the body. This avoids doubling failed work at every level of a formerly valid
chain. The observation never enters a shared memo or persistent store. Consuming it
marks the parent non-reusable. Further requests to the same child re-evaluate it.
Always surface store corruption and conflicting outputs.

For a synchronous batch, buffer completed reusable observations in dependency order.
Flush after 4,096 records or when accumulated encoded data reaches 4 MiB. A single record
can exceed that threshold. Each group uses a short SQLite transaction with full WAL
synchronization. No database write lock spans compilation, solver calls or test execution.
The caller sees a successful batch only after its last group commits. A failed write
discards tentative in-memory entries and fails the batch. Earlier durable groups remain
valid independently. A crash can lose buffered work. Single `run` calls continue to
persist each new reusable observation immediately. Hot SQL statements are reset and
reused under the store mutex.

The writer requests a [32 MiB page cache](https://sqlite.org/pragma.html#pragma_cache_size)
and [automatic WAL checkpoints](https://sqlite.org/pragma.html#pragma_wal_autocheckpoint)
at 8,192 pages. The latter threshold depends on page size and does not cap WAL growth.
These settings reduce repeated synchronization of small batches on large builds.
Full synchronization on every transaction is unchanged. The trade-offs are more
memory for the connection and longer individual writes.

## Parallel reads

For at least 128 top-level requests per worker, a parallel batch can open one
[read-only SQLite connection](https://sqlite.org/wal.html#read_only_databases)
per worker. Each reader requests a 4 MiB page cache. The writable handle first
reads the WAL so a new store has its shared index. Verify the file path on the
coordinator before and after each open. Keep live stores in place and use the
snapshot and signed cache formats for transfers. In-memory databases, file
systems without the SQLite moved-file check, small batches and serial evaluation
share the original connection. Disabled evaluation opens no additional readers.
Verbose statistics report the number of readers opened across all batches.

Each worker reads the same immutable graph snapshot. Query candidates and
payloads use short SQLite reads. This allows a reader to fetch blobs written
by the coordinator after the batch started, including results evicted from the
payload memo. Each hit still requires the same dependency validation and
integrity checks. Only the coordinator writes reusable results. As before,
offline trust revocation requires stopping readers and writers first.

## Binding reads

As described in [RFC 0012](0012-binding-pages.md), a snapshot has already
validated its sorted UUID and revision pairs against the semantic digest.
Compare those pairs directly for presence and implementation reads. A
running body reading a node or projected facet always uses its checked
payload. A matching implementation digest alone cannot validate a
different facet after an edit.

## Deferred intermediate blobs

When replaying a child query dependency, a matching trace, exact encoded identity
and checked output digest are sufficient to compare the observed value. Retain the
digest in the snapshot memo. A running body, public query request or cache export
always obtains and hashes the actual bytes before using them. A digest-only entry
is distinct from a materialized empty string. Concurrent readers can independently
fetch a deferred blob and upgrade the shared entry under the batch lock.

This can leave corruption of an unused intermediate blob undetected until someone
requests its bytes. It never allows those unchecked bytes into a compiler input,
test, result or export. Signing traversal (`CacheMode::LookupOnly`) checks
the full dependency closure, including blob integrity. Once checked, a
repeated trace read needs only the matching fingerprint. Verbose statistics
count persistent fingerprint-only
hits and actual blob reads per query. Multiple reads can occur during concurrent
upgrades. Changes to memo representation do not alter persistent identities.

All modes retain at most 32 MiB of duplicate query payload bytes
per engine after each group commits. A pending group can temporarily exceed that
budget. Keep all pending bytes available to dependent queries until SQLite commits.
Under the shared memo lock, discard excess payloads from the newly durable group
and keep the exact checked fingerprints. A subsequent byte request fetches and
rehashes its blob. The bound excludes the snapshot, keys, result objects returned
to callers and SQLite buffers. Signed exports refetch evicted bytes and
verify their digest before writing the corresponding file. This extra
publication I/O is outside the query counters. There is no total process
memory guarantee.

## Read-only explanations

`Engine::explain` is available on an idle, read-only engine. It takes
the same name, UUID and parameters as `run` and uses the same candidate
search and trace replay. In `CacheMode::Inspect` it never reads the output
blob. A direct `run` in that mode still fetches and verifies the requested
bytes. Intermediate reads can use previously checked output digests.
`graph.explain`, `graph.evidence` and `graph.diff` use this mode. Neither
read-only mode runs query bodies or persists new results. Only a
`LookupOnly` engine can sign a batch.

Read-only replay can encounter the same missing child in many historical
parent candidates. For the duration of a single top-level lookup, remember
identities for which all alternatives have failed. A repeated miss stops
that candidate without another walk. A cycle, depth limit or exceptional
child failure can depend on the active path. Stop adding misses after that
point. Never count a repeated miss as a query result or evidence. Drop the
entire set after this traversal so the next lookup can see a newly published
result. Executing engines use the ordinary dependency algorithm and never
consult this set. This changes neither query identities nor stored records.

Return the matching record if one exists, even after a
revert. Otherwise describe the newest candidate for the exact identity, including
the number of consecutive reads that matched. A changed input, missing child or
changed child output stops replay. Later reads remain unchecked. Without any
candidate the identity, version and environment are still available.

The trace describes what the earlier body observed. A stale record is never an
authorization to use its result. A matching record can contain a failed observation.
The worker pin describes who supplied the record directly. It does not describe
the origin of the entire dependency closure. Local durations include nested calls
and are excluded from fingerprints. Inspection neither invokes a body nor updates
the evidence store.
