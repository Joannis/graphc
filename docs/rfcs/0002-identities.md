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
