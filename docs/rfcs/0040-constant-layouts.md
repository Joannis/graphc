# RFC 0040 — Constants with shared types

Semantics 10 connects [typed constants](0032-typed-constants.md) to
[shared layouts](0039-composite-layouts.md). Use one declaration for
the type of a stored value, a function argument and a field of a larger
record. A type edit can invalidate a literal whose own revision is unchanged.

## Representation

Keep `graphc.constant/1` for fully concrete descriptors. With
`graphc.constant/2`, at least one descriptor position in `resources.type`
must contain a reference. A reference can be the whole type. For example
the following constant uses a shared point definition.

```json
{
  "format": "graphc.constant/2",
  "resources": {
    "type": {"ref": "4fe70a4a-0a10-4fd8-aabf-97f20dff2d29"},
    "value": {"x": 0, "y": 0}
  }
}
```

Derive one direct `layout` edge per distinct referenced UUID. Apply batch
name substitution only in type slots. Never rewrite a value as a reference.
Use `constantNode` for construction, including forward references.
`readConstant(snapshot, id)` resolves the type and checks the value. The
agent API validates new declarations in the fully assembled draft. Existing
values can become invalid during a related type edit. Full verification
checks every typed declaration, including unused ones, before commit.

## Verification and reuse

- The `constant_value` query checks the exact edges, input payload and
  referenced `type_layout` results. It emits the GCV1 representation of
  the equivalent concrete `graphc.constant/1` payload. Redirection to
  the same shape and value can leave consumers green. A function records
  a resource edge for each distinct `const` read and observes the query
  output. Its own layout edges remain limited to direct references.
- `graph.query` returns the declared type and literal under `resources`.
  Request `resolved_layout` for the expanded type. Use `graph.verify` with
  the constant ID to check one declaration, or `graph.explain` to inspect
  its cached query. Successful declarations contribute to `checked`.
- A full verification has to distinguish typed values from other constant
  nodes, including large fixture chunks. The local `constant-kinds` index
  stores one ASCII byte per UUID in sorted order, `1` for a reserved typed
  payload and `0` for other data. The key binds the complete constant
  node-set digest, index version 1 and the `constant_value` definition.
  The list is checksummed like the other local indexes. Its only purpose
  is to enumerate query roots. Lookup-only validation can read it but
  cannot write it. On a miss, classify the snapshot directly.
  Cache-disabled validation ignores the list. Each selected root still
  needs a matching verified query record for signing. No index entries
  are shared between machines. The local database remains trusted.
- Both [function summaries](0013-function-index.md) use recipe 5, with
  `constant_value` after `type_layout`. Follow incoming layout edges
  through dependent type declarations and constants, then resource edges
  to readers. Component selection includes the constant and every type
  needed to interpret it. A signed cache can include `constant_value`
  records. Older readers reject manifests containing the new query name.
- General graph resolution follows a resource edge into a constant with
  outgoing layout edges. Use the same group encoding as for a transitive
  layout read in RFC 0039, including tag 2 on external edges. Local
  revision and snapshot encodings, the SQLite schema and object ABI
  remain unchanged.

## Worked program

[The segment program](../../examples/segments.json) uses two points for
a segment and one segment constant for the origin. Its entry replaces
the endpoint and calls a separate squared-distance function. Both
contracts use 64-bit wrapping arithmetic. In particular, they establish
no non-negativity guarantee for the signed result after overflow.
