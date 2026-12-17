# 0018 — Addressing expressions within a revision

Accepted. The public operation catalog and structured diagnostics gain additive fields.
Wire version 1 and stored semantic values stay compatible.

## Goal

An agent changing a comparison in a large parser should need only the selected
subtree, its scope and the revision it inspected. The unit of identity, storage
and compilation remains a logical function. A path is meaningful **only within
one local revision**. [RFC 0042](0042-expression-identities.md) adds an
`expression_id` to each row for tracking an occurrence across edits.

## Selection

`graph.expressions` takes a function UUID, optional view selector and page
arguments. It obtains the checked function through the type query and walks
the payload and typed tree together. Rows are in preorder. Record fields are
visited in sorted label order. An implementation mismatch in the number of
children is an error. A literal remains one expression regardless of its
internal representation.

Paths use the JSON Pointer syntax relative to the function body. The empty
string selects the whole body. Each token is the canonical decimal array index
or a valid record field label. In `["record",{"n":["add",1,2]}]`, the addition
is at `/1/n` and the second constant is at `/1/n/2`. Operation tags, data in
typed literals, type descriptors, UUIDs, names, local indices and loop limits
are attributes. To change one, replace its enclosing expression.

- `path` starts the traversal at that subtree. `depth` counts expression edges
  relative to that root, between 0 and 48. A record field counts as one edge.
- `operation` filters rows by the typed operation name. `target` selects calls
  to one UUID. They do not change path or scope resolution.
- Each row gives the operation, compact type, path and selected attributes.
  `verbose` adds the selected root's full type, body, scope and query statistics
  once, independently of the page and filters. Scope includes all parameters
  and declared effects. Locals are indexed from the innermost binding.

## Replacement and errors

A function mutation may supply `edits` in place of `body` or `payload`. It must
include `if_revision`. Resolve 1–256 disjoint sites against the unmodified
body. Duplicate, overlapping, stale or unknown sites fail the whole operation.
Recompute call edges, check the candidate and apply normal authorization.
In a batch each item addresses the state staged by the preceding items.
The batch as a whole is atomic and type checked on its final state.

Expression diagnostics can include `location` with `field`, `path` and
`operation`. The path is relative to the indicated `body`, `predicate`,
`contract.requires` or `contract.ensures` value in the rejected candidate.
A mismatch between operands points at their consuming operation. The UUID
identifies the node that contains the expression. Source paths and diagnostic
information never enter a revision digest.

Traversal is bounded by the function limits. Pagination bounds materialized
rows. Selecting a subtree still requires inspecting the function locally.
Do not reuse a path after another edit without reading the new revision.
