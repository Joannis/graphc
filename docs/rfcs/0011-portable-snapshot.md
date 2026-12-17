# RFC 0011 — Portable graph snapshots

A `.gcs` file carries one complete, immutable graph view. Use it to move programs
between repositories or machines without copying a database. Preserve UUIDs, node
kinds, revision payloads, typed references and metadata. Omit local snapshot numbers,
branch names, history, query results, native artifacts and trust settings. Verification
obligations travel with the graph. Verification evidence travels separately using
[the signed exchange](0008-cache-exchange.md).

## Version 1

All integers are unsigned big-endian. Lengths count bytes.

| Field | Encoding |
| --- | --- |
| Magic and version | `47 43 53 01` |
| Node count | u32, at most 1,000,000 |
| Semantic snapshot digest | 32 raw bytes |
| Records | Exactly the stated count in strictly increasing UUID byte order |
| Archive digest | 32 raw bytes, then EOF |

Each record has a raw 16-byte UUID, u32 revision length, canonical revision bytes,
u32 metadata length and canonical metadata bytes. Each frame is limited to 16 MiB.
Use [the existing encoding and revision rules](0002-identities.md). The root digest
is independent of metadata. The archive digest is the GraphC `snapshot-file` hash of
all preceding bytes, including metadata. The whole file must fit within 4 GiB.

The writer hashes the stream while writing a private temporary file, synchronizes it
and publishes it with an exclusive hard link in the destination directory. It will
not replace an existing file. The filesystem must support hard links. An interrupted
write may leave a temporary file. The checksum detects corruption. It cannot establish
who supplied the file. Use `--expect` with a digest received over a trusted channel
to select a particular file. A graph may contain sensitive program data and metadata.

## Version 2

For views with explicit [expression IDs](0042-expression-identities.md),
use `47 43 53 02` and store the binding note in the metadata frame.
Keep all other framing, ordering and hashing rules. Require at least one
explicit assignment. Views with only implicit assignments still use version 1.

## Import

Read a bounded regular file without following a final symlink. Check record order,
canonical encodings, reference resolution, root and file digests, including an optional
archive pin. A valid checksum alone cannot authorize code, grant a capability or
establish a property. Default import requires an empty destination branch so it cannot
remove or overwrite existing specifications. Use an empty branch for staging or a
separate store, and then use semantic merge where appropriate.
[RFC 0025](0025-components.md) permits additive composition of one closed
module using the same file format.

The [native reader](../../include/graphc/Graph/Archive.h) returns an unpublished
transaction. The CLI applies the local launch policy including type, effect, test
and proof checks before ordinary compare-and-swap publication. It can reuse
compatible local or explicitly trusted imported evidence. A failed gate leaves
the branch unchanged. Verified queries can remain in the cache. Use `--no-cache`
for independent resolution. Graph files are a trusted operator interface, with no
filesystem methods exposed through MCP. File limits bound input, not total process
memory, so provision the importing host for the graph being loaded.
