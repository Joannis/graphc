# RFC 0012 — Structurally shared snapshot bindings

At one million nodes the first implementation spent seconds loading unchanged
payloads and tens of seconds copying bindings for a single edit. See the
[baseline measurements](../../benchmarks/RESULTS.md). A transaction can keep
the canonical snapshot digest while doing far less SQLite and decoding work.

## Storage

Schema 4 adds four tables in one transaction. Schema 1–3 stores upgrade on open.
Existing snapshots retain their original rows. Back up persistent stores before
upgrading, since older executables reject newer schemas.

A commit from an ordinary snapshot with at least 1,024 resulting bindings or
1 MiB of logical record data packs them in UUID order. Count the GCV1 bytes
of each revision and its metadata for every binding, including repeated
revisions. The count is available when hashing the immutable node. This
lets even a small graph with large [fixtures](0030-fixtures.md) open lazily.
Previously written snapshots retain their existing representation.
Subsequent commits from paged snapshots use the same format
even below that threshold. An empty result has no pages. The relationship
`snapshot_pages(snapshot, first, page)` is an immutable directory ordered by
the first UUID of each page. The directory is copied at commit. A sparse edit
replaces affected pages and reuses the rest. No parent snapshots need to be read
to resolve a binding. There is no current background coalescing or collection.

Each `binding_pages` row represents 1–1,024 consecutive bindings. Its key is the
`binding-page` digest of the following concatenation.

1. The raw RFC 0002 snapshot pairs, 16-byte UUID then 32-byte revision per record.
2. One byte per record in the same order, using the NodeKind ordinal in schema 4.
3. The 32-byte `binding-notes` digest of the corresponding `page_notes` data.

Notes store one big-endian unsigned 32-bit length followed by a GCV1 metadata
object or [annotated binding](0042-expression-identities.md) for each record.
Split at 4 MiB of encoded notes or 1,024 rows, allowing a
single larger note subject to GCV1 limits. Metadata stays outside graph identity.
Page boundaries depend on edit history. Hash concatenated **pairs** under
`snapshot` as before, independent of page layout. Portable snapshots omit pages.

## Reads and edits

Check page identity, strict ordering and the complete semantic digest on open.
Validate notes, node kind and revision hash when reading the corresponding data.
Enumeration via `nodes()` materializes the full immutable map and checks all edges.
An indexed lookup validates just the requested binding. A loaded snapshot can
retain its SQLite connection after the store goes out of scope. The store and
its snapshots synchronize lazy reads on the same connection. Loaded bindings
remain stable during concurrent reads and complete materialization.

`Snapshot::revisionOf` reads an optional digest from a checked binding
without touching the payload. Query trace replay uses it for existence
and implementation reads. A changed revision still invalidates a
consumer, while other facets require a checked materialized node.
A matching trace can reuse evidence despite damage to unread bytes on
disk. Accessing those bytes directly still fails, as does a fresh query
that needs them. Use a snapshot export to read and validate every node.

### Discovery

A snapshot search counts all matches but retains only a page of matching
UUIDs. The API decodes node payloads for returned summaries, so a selected
corrupt node still produces an error. A search does not check the integrity
of every unselected payload.

The first name search indexes names in memory on each relevant immutable
page. Validate the notes hash and lengths before decoding metadata. Retain
only named slots and their strings for this lookup. The index is populated
under the connection mutex and shared by forks that retain the page.
Replacing a page for a metadata-only rename starts a new index even though
the semantic digest is unchanged. No persistent format changes are needed.

Canonical UUID prefixes form inclusive binary intervals. ID-only searches
skip out-of-range pages without inspecting metadata. Default text search
still scans names for a substring match, even if the request itself looks
like a UUID. A binding contributes at most one result. Mode `name` checks
whole-string equality on explicit string names. Order is always UUID order.
There is no full-text index and a repeated name search remains linear in
the number of candidate bindings.

### Drafts

A draft forks a copy-on-write map of replacements and tombstones. Resolve outgoing
edges of every new payload and ensure no unchanged node references a deleted ID.
Historical `origins(revision,node)` entries allow reverse lookup through
`edges` even if several UUIDs share a revision. Filter candidates against the
selected manifest and add any staged references. Historical binding queries
read at most one matching page per ancestor. Semantic differences skip identical
pages, then compare individual revision and metadata bytes.

The local SQLite database, including auxiliary indexes, remains trusted. Checks
detect inconsistencies when data is read. They do not authenticate the database
or scrub every unreferenced byte during an incremental operation. This design
still does linear sequential hashing and copies directory rows on each edit.
