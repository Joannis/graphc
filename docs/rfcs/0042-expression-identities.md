# RFC 0042 — Stable expression identities and three-way merge

Two agents can change different parts of a function on separate branches.
The source expression that one agent reviewed may have moved by the time
the other agent integrates the change. Track occurrences across edits,
combine compatible changes in one draft and identify overlaps for review.
The [two-session example](../../examples/semantic_merge.py) exercises the
complete workflow.

## What an ID identifies

An occurrence is a source expression in one logical function. Address it by
the pair `(id, expression_id)`. Equal literals at two positions have different
IDs. A path or numeric worker site describes a position in one revision.
IDs follow the source traversal of [RFC 0018](0018-expression-paths.md),
including sorted record labels. A typed literal occupies one site. Tags,
target UUIDs, labels, type descriptors and literal data are attributes.
The limits remain 4,096 occurrences and a maximum depth of 48 from root zero.

The function remains the unit of dependency tracking, compilation and
verification. An ID makes no claim about the current value, type, scope or
authority to edit an expression. Inspect the selected view and supply its
`if_revision`. A missing ID is a `path` error. Never fall back to a previous
path. A helper created by extraction has its own function UUID and its own
occurrences. The replacement call is an edit in the caller.

### Assignment version 1

Use the [GCV1 and hash conventions](0002-identities.md) throughout. UUIDs
are canonical strings, digests are lowercase hex and ordinals are zero-based
source preorder positions. `named` is GraphC's deterministic UUIDv8 function.

1. A binding without annotations has an implicit ID at each ordinal `i`,
   `named(GCV1(["graphc.expression/1", id, revision, i]))`. This also covers
   old snapshots without writing to them.
2. Resolve a mutation's disjoint selectors in the original body. Match
   expressions inside each selected subtree independently and preserve all
   IDs outside those subtrees. For a whole body or payload edit, match from
   the root. A metadata edit keeps the assignment.
3. Split an operation into its attributes and ordered operands. Replace each
   operand in the source value with a null hole. Index subtrees by
   `hash("expression-subtree", GCV1([1, operation, child_digests]))`.
   In old preorder, retain an exact subtree occurring once on each side.
   Confirm equality recursively before copying its entire assignment. This
   handles a moved subtree even when it contains repeated children.
4. Pair remaining roots in corresponding slots, descending through unchanged
   operations. Match record fields by label. For equal arity at the same
   paths, an attribute edit can preserve corresponding operands. An operator
   change can retain identical operands. Never assign one ID twice.
   Swapping two unique operands in one body replacement moves their IDs.
   Editing two selected literals separately keeps the IDs of their slots.
   Explicit selectors give the author control when several matches look alike.
5. Compute `seed = hash("expression-edit", GCV1([1, id, old_revision,
   new_revision, old_assignment]))`. The old assignment is the stored vector
   of UUID strings, or an empty array for implicit IDs. Give each unmatched
   occurrence `named(GCV1(["graphc.expression-edit/1", seed, i]))`.
   Replaying an identical transition reproduces its assignment, including
   during preview and staging. There is no global registry of retired UUIDs.
   Removing and rebuilding a subtree can give its children new IDs even if
   the function returns to an old revision.

The native [expression API](../../include/graphc/Graph/Expressions.h) exposes
`expressionIDs`, `trackExpressions` and `withExpressionIDs`. `Transaction::put`
tracks ordinary edits between executable functions. `putExact` installs an
already selected binding, including an implicit assignment. Low-level clients
remain responsible for checking a candidate before publishing it.

## Agent surface

- `graph.expressions` returns `expression_id` on every row. Select at most
  one of `expression_id`, `path` and `site`. Existing filters, relative depth
  and scope inspection apply after selection.
- `graph.mutate` accepts 1–256 disjoint `edits`, each with `body` and exactly
  one of `expression_id` and `path`. Mixed selectors resolve together before
  any replacement. `graph.extract` uses the same choice of selector. Both
  require `if_revision`. Expression IDs are literal UUIDs scoped to the
  function. Batch aliases still name graph nodes.
- `graph.diff` with a function `id` compares occurrences in the two views,
  in UUID order, with ordinary paging. Each changed row has `expression_id`,
  `changes` and the available `before` and `after` locations. A row is
  `added` or `removed`, or lists one or more of `moved` (path), `operation`
  (source value with holes) and `operands` (immediate ordered child IDs).
  A leaf value change alone produces one row. The header includes available
  `previous` and `revision` digests. This read runs no queries.
- Ordinary `graph.diff` and `graph.history` use `expression_ids` for a change
  of assignment at the same semantic revision. A body edit already has its
  ordinary revision event. A [batch review](0031-batch-review.md) pins the
  binding data before and after each touched UUID, including its assignment.

## Merge rules

`graph.merge` reads an immutable source head, optionally pinned by `if_source`.
The target includes all current draft edits. Compare both against their
unique best common ancestor. Preserve one-sided changes and accept identical
changes. Divergent edits to other node kinds, independent introductions of
different bindings for one UUID and deletion against modification conflict.

For functions present in all three views, merge top-level metadata by key.
An absent key differs from an explicit null. Merge a metadata-only change
with a body edit. Divergent semantic changes involving a different interface
or effect declaration require review. Within the body, compare the source
operations, their ordered operands and their identities recursively.

- Combine independent operand edits. Coalesce identical changed code,
  keeping the target's occurrences when independently inserted IDs differ.
  An identity-only replacement also counts as a change. A later edit to an
  occurrence with different ancestry can therefore require manual resolution.
- Follow a surviving occurrence through insertion or removal of a strict
  wrapper, or through a complete sibling permutation, when the alignment
  is unambiguous. Removing a wrapper on one side requires the other side
  to leave discarded operations and siblings unchanged. If both sides add
  a wrapper, require the same identities and values outside the old site.
  Allowed operations are wrapping arithmetic, comparisons, strict Boolean
  operations, bitwise operations, shifts and array construction. Moves across
  binders, branches, assertions, calls and potentially failing operations
  require review. Disable move and shape reconciliation in output functions.
- Match record construction by field label, allowing independent additions,
  removals and edits. For an array size change on one side, require a unique
  ordered subsequence of unchanged operands, by both content and identity.
  Preserve edits to the surviving elements. Deletion against an edit conflicts.
- Reject competing replacements, ambiguous moves, incompatible attributes
  against a nested edit, or any result that duplicates an occurrence.
  Treat typed literal data atomically. This procedure does not attempt
  algebraic equivalence or prove that independent changes compose correctly.

Reassemble the tree, derive dependencies from the combined payload and
validate limits, references, authority and types on a private fork. Only
a successful merge replaces the draft. Normal verification, publication
policy and target head comparison still apply at commit. A content conflict
returns `ok: false`, `base`, `source_commit`, the number of conflicting
nodes in `count` and up to 100 UUIDs in `conflicts`. Up to 100 entries in
`conflict_details` identify `id`, `reason` and, for an expression conflict,
the **base** `expression_id` and `path`. A field addition can include `label`.
Validation failures use ordinary diagnostics. Neither case stages a partial
result. Inspect the base, source and draft separately before resolving an
overlap.

| `reason` | What needs review |
| --- | --- |
| `overlap` | Both editors changed the same leaf. |
| `replacement` | A replacement or removal prevented alignment with a retained site. |
| `structural_change` | An operator or attribute change overlaps a change inside the expression. |
| `ambiguous_move` | Several occurrences or a partial permutation make the match ambiguous. |
| `incompatible_move` | An edit crosses an unsupported boundary or the two orders disagree. |
| `array_resize` | Both sides changed the array length. |
| `duplicate_identity` | The candidate would place one occurrence in two positions. |
| `added_both`, `delete_modify` | Competing additions, or a deletion against an edit, of a node or field. A removed array element can also conflict with an edit. |
| `interface`, `effects` | A signature or effect change overlaps another semantic edit. |
| `metadata`, `metadata_limit` | Metadata changes disagree on a key or exceed 64 KiB together. |
| `node` | Divergent changes to a binding outside function merging. |

## History and compatibility

Schema 6 adds `merge_parents(snapshot, parent)` with snapshot foreign keys,
unique pairs and `parent < snapshot`. Keep `snapshots.parent` as the first
parent. Each successful merge of a source outside the draft's ancestry
records that commit, even if its changes already agree. At most 256 source
commits may be staged in a transaction. Stage and fork the parent set with
the bindings. Persist both in the same commit transaction. An abort, failed
check or stale publication leaves the branch and its ancestry untouched.

Follow both edge types, including staged source parents, to find common
ancestors. Discard each common ancestor that is a direct parent of another
common ancestor. Multiple remaining candidates yield a `conflict` diagnostic.
`graph.history` keeps first-parent order. `verbose: true` adds the selected
head's `merge_parents` in ascending commit order. Migration leaves historical
rows intact. Older branches can lack shared occurrence IDs or recorded merge
parents. Reconcile such differences explicitly when the alignment is unclear.

The [dense and paged](0012-binding-pages.md) binding note is one GCV1 value.
An implicit binding stores the original user metadata object. A function
with explicit IDs stores `[1, metadata, ids, checksum]`. The checksum is
`hash("expression-bindings", GCV1([1, id, revision, ids]))`. Require a
nonempty, unique, complete vector of UUIDs in preorder. The implicit sequence
has only its original object encoding. Validate notes on read and check
coverage when loading the function body. User metadata stays independent,
including a user key named `expression_ids`.

Use [GCS1](0011-portable-snapshot.md) unchanged when all assignments are
implicit. GCS2 changes byte four to `02` and writes the binding note in
each metadata frame. Require at least one annotated node in GCS2. Check
the binding and file digests, frame limits and normal graph constraints.
An archive carries one view, without ancestry. Composition keeps the local
assignment for an existing UUID at the same revision. An archive checksum
detects corruption and conveys no authority or guarantee of provenance.

Canonical node bytes, semantic snapshot digests, dependency fingerprints,
worker sites, object ABI and evidence keys exclude occurrence IDs. Source
stamps include the shared source grammar and limits. The CLI wire protocol
remains 1, semantic format 10, worker protocol 7 and object ABI 5.
