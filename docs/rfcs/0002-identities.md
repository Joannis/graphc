# RFC 0002 — Graph identity and snapshots

A logical UUID is distinct from a revision digest. References encode logical UUIDs so
updating a callee leaves its callers' local revisions intact. Shared revision content is
allowed. A graph snapshot binds each UUID to a revision and records nonsemantic metadata
separately. The graph digest is a function of its sorted semantic bindings. Historical
commit identity also distinguishes parents and metadata edits.

Use a branch head compare-and-swap inside one SQLite write transaction. Authors can
stage changes without holding a database write lock. Validate the final set of references
at the transaction boundary so a group of recursive nodes can be inserted atomically.
Start with full snapshot binding tables. This trades write amplification for simple
historical reads and isolation. Measure before introducing persistent trees.

Fingerprint selected dependency facets independently. A full revision is a safe local
fallback when the consuming query cannot justify a narrower read. Resolve transitive
reads separately and group cycles deterministically.

## Version 1 byte format

[RFC 0043](0043-dynamic-values.md) adds a canonical version 2 for values
containing binary64 numbers or integers above the signed 64-bit range.

All lengths and counts are unsigned 32-bit big-endian integers. Strings are valid UTF-8
bytes prefixed by byte length, without Unicode normalization. A value starts with ASCII
`GCV` and byte 1 followed by exactly one tagged item. Nested items omit the header.

| Tag | Body |
| --- | --- |
| 0, 1, 2 | null, false, true respectively, no body |
| 3 | signed two's-complement 64-bit integer, big-endian |
| 4 | string |
| 5 | count, ordered items |
| 6 | count, strictly increasing string keys (without item tag) each followed by an item |

Inputs are bounded to 16 MiB, depth 128 and one million values including the root.
Reserve a collection's entire child count from this shared budget before allocating
storage or decoding children. Map keys have no separate value tag and do not consume
the value count. Reject unknown versions, truncation, trailing bytes, noncanonical
maps and unsupported scalar types.

Digests use BLAKE3-256 over ASCII `GraphC`, byte 1, one byte domain length, the nonempty
domain and the message. Hex text uses lowercase. UUIDs in values use canonical lowercase
hyphenated text. Random IDs use UUIDv4. Deterministic imports take the first 16 bytes of
the `uuid` digest of the name, setting the UUIDv8 version and RFC variant bits.

- `revision` hashes a value array of kind name, payload map and sorted unique edge pairs
  of target UUID and facet name. Order by UUID bytes then DependencyKind ordinal. No
  resolved references enter the encoding.
- `snapshot` hashes concatenated 16-byte IDs and 32-byte revisions in ID order.
  SQLite snapshot numbers are local history references. Each binding carries
  independent metadata, including provenance, and optional
  [expression identities](0042-expression-identities.md).
- `facet` hashes a value array of node kind, facet name and selected payload fields.
  Implementation uses the full revision. ABI includes interface and layout. Contract
  includes interface, effects and resources. Other facets select their namesake field.
- For `resolved()`, follow implementation edges transitively. Also follow layout edges
  into types with outgoing layout edges under [RFC 0039](0039-composite-layouts.md).
  Apply the same rule to resource edges into constants with layout dependencies under
  [RFC 0040](0040-constant-layouts.md). Other edges read a local projection.
  Within each SCC, sort members by ID. For each member
  concatenate ID, local revision and `scc-inputs` digest of its ordered reads. Internal
  edges encode byte 0. Transitive external layout and resource reads use byte 2 and a digest. All
  other reads use byte 1 and a digest. Hash the resulting fixed
  width records under `scc`. Each result is the `member` digest of group digest and ID.
  Consumers of a local facet still need to record any further assumptions.
- `blob` hashes opaque bytes. Reads rehash blobs, revisions and snapshot bindings.
  Hash checking detects corruption. The local database and the process controlling its
  filesystem permissions remain trusted.

Schema 1 uses SQLite application ID 0x47524331, STRICT tables, foreign keys, WAL for
file stores and FULL synchronization. It refuses to adopt unrelated databases. An
uncommitted preview has ID zero. In schema 1 each commit copies bindings, sharing
revision and edge rows. [RFC 0012](0012-binding-pages.md) adds structurally shared
pages and lazy payload validation for large graphs in schema 4. Queries
against an existing snapshot have indexed UUID lookup. SQL reverse lookups use the
target and binding indexes. There is no garbage collection yet.

A store retains one validated immutable snapshot. The lookup key contains the local
snapshot number, which distinguishes metadata-only changes, and SQLite's
[`data_version`](https://sqlite.org/pragma.html#pragma_data_version) from the same
connection. Re-read the branch root for every head request. A commit from another
connection conservatively forces revalidation. Same-connection graph writes always
allocate new snapshot numbers. A transaction caches its validated preview until its
next edit. Forks and readers retain their original immutable bindings. A lazy, shared
reverse index over those bindings serves both SCC traversal and agent operations.

## Binding history

Resolve a branch to its local commit number before walking parent links.
`Store::nodeHistory` compares the two indexed bindings for a single UUID at each
commit and its first parent. Return additions, removals, changed revisions,
metadata and identity-only changes in descending commit order. Absence at
both commits is unchanged. This
walk uses the existing SQLite schema and does not materialize graph snapshots.
Like the parent links, it represents first-parent history. Reusing the returned
head for subsequent pages keeps the walk stable across concurrent commits.

The store forbids changing the kind of an existing binding in place. Two branches
can independently introduce the same UUID, or a later commit can restore a removed
UUID. A mismatched kind in a comparison is a potential specification change.
Report both kinds, skip incompatible payload fields and require conflict resolution
when merging independent introductions. History and diff use immutable local
commit IDs. A semantic digest alone would lose metadata-only edits.
