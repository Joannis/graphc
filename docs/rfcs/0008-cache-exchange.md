# RFC 0008 — Signed cache exchange

Accepted for opt-in transfers between workers. A local SQLite store remains sufficient.
Use a mounted POSIX directory or copy the closed batch to another machine. There is no
network daemon, shared SQLite database, scheduler, remote execution or automatic upload.

## Trust boundary

The operator selects a trusted producer by the BLAKE3 `worker-ed25519` digest of its
32-byte public key, provisioned independently of the cache. Treat signing authority as
authority to supply executable code and verification evidence. Trust includes the worker's
toolchain, local database, build configuration, libraries and runtime. A signature authenticates
an assertion by that worker. It cannot establish that the worker ran the right compiler,
or that a solver answer is mathematically correct. Do not trust a key supplied by a graph
or an untrusted cache. Cache objects include semantic material in cleartext, including
full [binary test fixtures](0030-fixtures.md) for selected test queries. Limit sharing
to authorized readers. The CAS and its mount must meet the operator's availability needs.

The signing and ingestion API is separate from the MCP server and agent operations.
A signing file is `GCK 01` (three ASCII bytes and byte 1) and a 32-byte random seed.
The CLI creates it exclusively with owner-only permissions. Keep it outside the cache.
Use [libsodium's Ed25519 detached signatures](https://doc.libsodium.org/public-key_cryptography/public-key_signatures).
Only export locally validated, reusable built-in queries for one committed snapshot.
No verification, compilation or execution runs during export. Unpublished drafts and
obsolete historical candidates are excluded. Export rejects producer stores containing
imported records, including when signing a result that could depend on an imported child.
Native callers can evaluate queries against a preview or a snapshot loaded
from a different store. Before opening the signing key or writing any cache
files, require a positive snapshot number bound to the same semantic digest
in the producer's store. This permits pinned historical commits. Matching
local commit numbers alone would allow unrelated views to be signed.
[RFC 0025](0025-components.md) extends this check to closed subsets of a
committed source, with the signed manifest scoped to the subset.

`graphc cache export` selects main by default. Choose a branch with `--branch`
or a pinned local commit number with `--snapshot`. Use the latter when exporting
both the graph and its cached results during concurrent development. With an explicit
`--policy`, first resolve all its requirements in lookup-only mode. Return exit 2
without writing any cache files if observations are missing or insufficient.
Only `graphc verify` or another evaluating operation can fill those gaps.
Every output selected for signing is read and hashed during lookup. The
32 MiB query memo can discard durable payloads. Publication fetches and
rehashes evicted bytes individually, rejecting missing or changed data
before writing its file. A fingerprint-only inspection cannot be signed.
The policy is a local signing prerequisite. The signed message still describes
individual records and their source snapshot. It carries no authority to override
the consumer's publication policy. Without the option, a partial cache is allowed.

## Transfer only passing tests

Append `--tests-only` to both commands to share deterministic test observations
without accepting another machine's compiled code or formal results.

```sh
graphc cache export DB DIR --sign KEY --policy release --tests-only
graphc cache import FRESH_DB DIR MANIFEST --trust WORKER --tests-only
```

Use a fresh transfer directory. Keep the signing key private and obtain the
worker pin and manifest digest independently of the transfer. The producer
still needs a committed local snapshot and a store free of imported results.
An explicit policy must pass in lookup-only mode before filtering. The export
selects only passing `run_test` rows without capability replay. If none qualify,
the receipt reports zero records and bytes with no manifest. Skip the import
and run verification normally.

The format and signature are unchanged. Import checks each record and rejects
the entire batch on any out-of-scope entry. The complete input trace remains
attached to each test. The consumer checks the current test revision, including
arguments, expected values, seeds and predicates, and resolves dependencies
such as fixture bytes and compiled callees locally. Test details can contain
input and output data. Share them only with authorized readers.

Apply the current graph to the fresh store under its normal policy. A cache
miss executes the test. A hit is empirical evidence only. Contract checks
remain independent. Compare `stats.test_reused` (persistent `run_test` hits)
with `stats.test_executions` (actual invocations of the test evaluator).
Use `--no-cache` for an independent run.

## Format 1

All references are lowercase 64-character digests. Files are immutable. Publish temporary
files with a hard link, checking any existing destination. Publish the manifest last.

- A `blob` file is the raw output, including object code, IR or evidence.
- A `cache-page` file is a GCV1 array of 1–256 records. Each record contains the decoded
  query identity, decoded dependency trace and output digest as a three-element array.
  The entire batch is strictly increasing by query identity digest.
- The signed message is the GCV1 encoding of
  `["graphc/cache/ed25519",1,worker,source_snapshot,record_count,[page_digests...]]`.
  The `cache-attestation` file is the 32-byte public key, 64-byte signature and that
  exact message. Its digest selects the batch. The snapshot digest provides provenance.
  Matching queries can be reused in other snapshots.
- Limit files to 16 MiB, total transfer to 4 GiB and batches to one million records.
  Directories must support exclusive creation and hard links. Ingestion reads regular
  files by digest without following symlinks. Partial exports can leave orphaned blobs.

Verify the selected digest, worker pin and signature before parsing the manifest. Check
every page, record and output. Insert the whole batch atomically, rejecting conflicting
results. Import writes no graph bindings. A signed row is only a candidate. The existing
query engine must match version, environment, parameters and replay the recorded reads.
A valid row for another target cannot bypass local target checks.

Schema 3 adds a nullable worker digest to query records. A null value means a local
producer. Explicit import grants durable trust to that store. To revoke trust, stop users
of the store and run `graphc cache clear DB --all`. This drops **all** query rows,
including local derivatives. It preserves graph history and the blob store. There is no
online revocation, key rotation service, garbage collector or independent proof checker.

## Compatibility

Built-in query versions include a stage-specific source stamp from
[QueryVersions.cmake](../../cmake/QueryVersions.cmake). CMake computes a SHA-256 build
version from an ordered list of source digests, without paths or clocks. BLAKE3 remains
the content identity algorithm. Edits to those files can conservatively miss even when
behavior is unchanged. Maintain the lists and bump the explicit revision for changes
outside those inputs. The build assumes compatible upstream packages with the recorded
versions. It does not measure local patches, compiler miscompilation or host compromise.
Test evidence includes the target and runtime limits, including sanitizer mode. Solver
evidence includes the solver version and options. Recompute locally with `--no-cache`
when those trust assumptions are inappropriate.
