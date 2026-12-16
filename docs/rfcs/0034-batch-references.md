# RFC 0034 — Local names in a batch

An agent can add a function and its callers, contracts and tests in one
operation. Repeated UUIDs consume tokens and a mistyped ID can be hard
to locate. This RFC adds local names to the existing batch syntax. The
storage model continues to use only logical UUIDs in reference positions.

## Authoring

Pass this object to `graph.preview` or `graphc preview DB`. Add a `tx` for
`graph.batch`. With `graphc apply DB`, the selected verification policy
also runs before publication.

```json
{
  "changes": [
    {"op":"graph.add_test","args":{
      "id":"$sample","subject":"$inc","args":[41],"expected":42}},
    {"op":"graph.create","args":{
      "kind":"function","id":"$inc","name":"increment",
      "payload":{"interface":{"params":["i64"],"result":"i64"},
                 "effects":[],"body":["add",["arg",0],1]}}}
  ]
}
```

The response includes a `refs` object mapping `inc` and `sample` to their
UUIDs. Use those IDs for later calls. The identifiers in this object have
no dollar prefix. For instance, an existing function can be referenced
by passing `"refs":{"inc":"20000000-0000-4000-8000-000000000001"}` along
with just the first change.

## Resolution rules

1. Read the optional input `refs` object. Every value must be a UUID.
   A name matches `[A-Za-z][A-Za-z0-9_]{0,62}` and is case-sensitive.
2. Collect the declarations across the entire batch. An `id` of the form
   `$name` in a `graph.create` or `graph.add_test` declares a name. Reject
   duplicate declarations. Generate a fresh UUID for each declaration
   missing from `refs`, unless checking a prior review. The union of
   supplied and declared names can contain at most 256 entries.
3. Apply each change to a private fork, using the map to resolve only
   typed UUID positions. Validate the final state as for ordinary edits.
   This permits forward calls and mutual recursion. An update to a newly
   created node must still follow its creation. Referencing a name never
   grants permission to replace, remove or rebind an existing node.
4. Return the complete `refs` on success when nonempty. These names last
   for one request. They have no relationship to display names, public
   entry names or names used in earlier batches.

Supported positions are node IDs, explicit edge targets, `call` and
`const` targets in function bodies and expression edits, test subjects
and fixture UUIDs, contract subjects and assumptions, proof targets,
export targets and the keys of export contract pins. Two keys resolving
to the same contract are rejected. The resolver never substitutes in
metadata, input strings, expected bytes, structural literals, digest
pins or opaque data.

## Reproducibility and review

Two independent runs with fresh UUIDs intentionally name different
objects. To reproduce a program, use the same `refs` or supply UUIDs
directly. The [named batch](../../examples/references.json) and its
[explicit equivalent](../../examples/release.json) produce identical
revisions and snapshots when assigned the same IDs.

Within one session use [graph.stage_review](0035-staging-a-review.md).
To replay across sessions, send `refs` back with the same changes and
`if_review`. For anonymous additions, also insert the returned
`generated` UUIDs by index as in [RFC 0031](0031-batch-review.md).
The version 1 review digest is computed from the resolved operations.
If `refs` is nonempty, use the `edit-review` domain and GCV1 encoding
of `[2, version1DigestHex, refs]`. This pins the complete mapping, including
unused supplied names. Batches with no bindings retain their previous
review identity. Neither form of the digest confers authority.

The [integration test](../../tests/Integration/refs.py) covers both
transports, review, rollback, protection checks, typed data, proof and
export binding. Use the [wire benchmark](../../benchmarks/references.py)
to measure the cost of the names and the returned UUIDs together.
