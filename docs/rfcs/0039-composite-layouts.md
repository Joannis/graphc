# RFC 0039 — Shared types inside type declarations

Semantics 9 extends [shared layouts](0036-shared-layouts.md) to declarations
that depend on other declarations. A point and a segment can share the
same definition across functions, constructors and snapshots.

```json
{
  "format": "graphc.type/2",
  "layout": {
    "record": {
      "start": {"ref": "4fe70a4a-0a10-4fd8-aabf-97f20dff2d29"},
      "end": {"ref": "4fe70a4a-0a10-4fd8-aabf-97f20dff2d29"}
    }
  }
}
```

## Encoding and scope

- Keep `graphc.type/1` for concrete descriptors without dependencies.
  The new format requires at least one nested reference. A bare alias
  cannot consume a structural level, so we exclude it here.
- Use `ref` only in descriptor positions. Array elements, record fields and
  either arm of a result can refer to a type. Each referenced UUID adds
  one distinct direct `layout` edge. The example has one edge.
  Forward references and batch names work as in [RFC 0034](0034-batch-references.md).
- In C++, `typeNode` checks the declaration syntax and derives the edge set.
  Use `readLayout(snapshot, id)` for the concrete type. When constructing
  a batch the shape of another declaration may still be unknown.
  Only resolving the final graph establishes validity. On the agent API,
  use `graph.query` with `layout` for the original descriptor and
  `resolved_layout` for the expanded shape.
- Reject by-value cycles. Explicit recursion in the general graph is still
  allowed. The compiler has no pointer or recursive heap value representation.
  Structural equality, the eight-level bound and the 64-slot bound apply
  after expansion. Exports and verification predicates still use concrete
  descriptors.

## Resolution and invalidation

Resolve one root with a local table of in-progress and completed layouts.
A revisit of an in-progress entry denotes a cycle. Every step into another
declaration adds at least one level. A valid tree has one root and at most
64 nodes at each deeper level because every child contains a scalar slot.
Enforce both bounds while walking the graph, including on invalid input.
A shared child reached through a second path still contributes its full
shape to the enclosing type's depth and width checks.

The `type_layout` query tracks the full revisions and exact edges of all
visited declarations. Its output contains only the concrete descriptor.
Redirecting a reference to an identical shape leaves the result green.
Component selection uses the same resolver to include every nested type.

The local facet fingerprint remains a projection of the descriptor as
written. For `Snapshot::resolved`, a layout read of a type with outgoing
layout edges now follows that target's group. This applies in both passes
of the SCC walk, including to cyclic opaque graphs. Encode a transitive
external layout read as byte 2 and the resolved member digest. Internal
edges still use byte 0. Terminal reads and external implementation reads
still use byte 1 and a digest. Graph revision hashes and snapshot identity
stay unchanged.

Both built-in function summaries use recipe 4. The aggregate input key
already contains the complete type set. When comparing with a previous
snapshot, walk incoming layout edges through dependent type declarations
once. Schedule direct function readers for checking and include the
callers of functions using an affected layout in their interface. A
body-only use does not propagate through the function's signature.
Preview uses the same candidate set. Ordinary queries then determine
which outputs actually change. A release must still validate all declared
layouts and obligations.
