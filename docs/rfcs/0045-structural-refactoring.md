# 0045 — Structural search and coordinated refactoring

A single request can identify a repeated computation and replace every
occurrence with a call to one helper. The agent can review the scope,
declarations and evidence before deciding whether to stage the change.
Both operations work on semantic graph snapshots. They read function source
and the existing `type_check` result. No MLIR or LLVM rewriting is involved.

## Selecting occurrences

`graph.find` defaults to `mode: "expressions"`. Choose a view as for
`graph.expressions`. Limit the search to one function `id`, a nonempty
set of `ids`, or the functions in one exported `module`. An
`expression_id` requires `id` and must resolve in that function. Unknown
occurrences fail, even if an old path now names a different expression.

The root filters `operation`, `target` (call or constant UUID), `capability`,
`type`, `pattern` and `group` all apply together. Target searches use
incoming implementation or resource edges to select candidate functions.
Each candidate is checked in the selected view. Return matches in function
UUID order and source preorder. Each includes the owning `id` and `revision`,
`expression_id`, current `path`, `operation` and resolved `type`. A verbose
reply also includes the source `body` and analysis statistics. `functions_scanned`
counts candidate functions examined, including cached type checks.

A pattern uses source syntax in expression positions. For example, the
following matches a Celsius conversion whether the operand is an argument,
a local, a literal or a sensor read.

```json
{"pattern":["add",["mul",{"bind":"celsius","type":"f64"},1.8],32.0]}
```

- A hole can name a capture with `bind`, use `any: true` or constrain
  `operation`, `type`, `target` or `capability`. Labels follow the record
  field grammar. A repeated name requires identical typed expressions,
  including the same binders for their free locals. Result `bindings`
  describe the first occurrence of each name.
- The source grammar determines operand positions. Literal payloads,
  type descriptors, record keys, indices, operation names, loop bounds,
  capability names and UUIDs are attributes. They compare exactly. A record
  value that happens to contain a field called `bind` stays data.
- The type filter resolves shared layouts. A literal's source descriptor
  still participates in exact source comparison. Integer `2` and floating
  `2.0` are distinct. Source size and nesting limits also apply to patterns.

### Analyses

| Mode | Scope and result |
| --- | --- |
| `duplicates` | Same selectors as expressions. Return groups with at least `min_size` source operations (default 3) and `min_count` occurrences (default 2). Each row has a sample location, a `group` key, size, occurrence count and distinct function count. |
| `callers` | Use `target` to find all other functions that can reach it through calls. `distance` is the shortest call path length. |
| `capability` | Use `capability` to find actual external operations (distance 0) and all their callers. A declaration alone does not count as a use. |
| `unused_parameters` | One row per parameter index absent from a function body. A predicate or public binding can still require it. Supports function scopes. |
| `unreachable` | Functions outside the forward closure of the checked public exports and optional function `roots`. An empty root set yields `has_roots: false`. |
| `unused` | Declarations outside that closure after additionally retaining policy subjects and pins, all non-declarations and their dependencies. Tests, proofs, contracts, fixtures and opaque bindings stay in the graph. |
| `impact` | Supply `id` or `ids` for the union of their reverse closures. Roots have distance 0. Results include counts by node kind and affected export names. |

Duplicate detection hashes `[1, operation, resolved_type, child_digests]`
under `structural-expression`. The operation retains all attributes and
has null in each operand position. Child digests are hex strings in source
order. Size counts each source occurrence once, including a composite
literal. The index is per request and limited to 250,000 distinct candidate
groups. Use a smaller scope or a larger minimum size for bigger searches.
A key identifies a typed shape. Equal shapes can read different inputs or
different local bindings. Extraction builds each candidate helper and
compares its full body and signature.

Rank groups by `(count - 1) * size` descending, breaking ties by digest.
This ranks repeated source operations and makes no prediction of machine
code size. Each group includes the representative operation and type name.
Use `verbose` to inspect a sample body in the same request.

All modes count the complete result and materialize the requested window.
The usual `limit` and `offset` apply. Explicit UUID sets have 1–16,384
distinct members. Reachability uses visited sets, including for recursive
components. The `removable` flag denotes membership in the whole unused
set. A smaller requested deletion must also have no references from outside
that selection.

## Planning a change

`graph.refactor` takes 1–32 ordered `steps`. Each step reads one immutable
view and writes to the transaction fork. Later steps see the earlier steps'
results. The request fails on no matches, an unknown action or field, or
an incorrect positive `expect` count. `if_revision` pins `id`, except for
inline where it pins the callee `target`. The ordinary graph, descriptor and
function bounds apply. Generated operand copies are charged before expansion.
The planner permits at most 64 MiB of changed bindings across the steps.

### Replace

Use a structural selector and `replacement`. A template object
`{"use":"x"}` in an operand position substitutes the bound subtree.
Unknown captures fail. Within a step, replacements address only the source
view. Nested matches fail by default. Choose `overlap: "outermost"` or
`"innermost"` for disjoint edits. Reference indices adjust under `let`
and `fold`. Reject an attempt to move a local past the binder that gives it
meaning.

This action expresses an intentional program change. In particular copying
a capture may duplicate a provider call, dropping one can remove a failure
and reordering two may change output. Verification checks the program's
declared obligations. To require preservation of observable behavior, add
the [equivalence gate](0046-equivalence.md#transactional-gate).

### Extract

Use a structural selector and `name`. Optionally supply `helper_id`,
including when a later step needs that UUID. By default generate a UUID
with `NodeID::named` from the encoding of `["graphc.extract/1",
snapshot_digest, first_function_uuid, signature, body]`. Display names
and guard fields have no effect on the generated helper's semantic identity.

A named operand becomes an argument. Additional free argument and local
reads become parameters in first-use order, reusing repeated reads of the
same binding. Each explicitly matched occurrence is evaluated separately,
including repeated captures. The helper declares only the byte effects
and capabilities required by its retained operations and callees. All
sites must yield the same body and signature. A match with incompatible
captures, more than eight parameters or more than 64 input slots fails.

Moving a nontrivial capture to an argument requires an unconditional
evaluation before any retained operation that could fail or have effects.
The check is conservative. It rejects conditional branches, assertion
bodies, delayed loop operands and motion past a retained computation.
The combined graph must bound every path through the new helper within
256 frames. A contract may need a new callee assumption. The planner
leaves this decision to the specification author.

### Inline

Set `target` to a callee UUID. The optional scope selects callers. A
specific `expression_id` can select one call inside `id`. Inline nested
calls from the inside out. Bind each argument to a `let` in source order,
including unused arguments and those used more than once. Shift outer
locals in later arguments and resolve parameter uses under the callee's
own binders. Reject recursive paths and paths where removing a frame
could avoid a depth failure. Inlining preserves the declaration. Use
a subsequent prune step to remove it if no retained node needs it.

### Signature

Supply `id` and a new `params` list, `result`, or both. Unspecified parts
stay unchanged. Effects and capability declarations stay fixed.

- An integer keeps that old parameter at the given position in the new list.
  Old indices are distinct. Omit an index to remove it.
- `{"type":"bool","default":false}` inserts a typed parameter. Supply a
  raw value matching its type. Existing calls receive a typed literal and
  attached test cases receive the value.
- `{"from":0,"type":"i32"}` requests a numeric conversion. Callers cast the
  original input to the new type. Existing uses inside the body and
  predicates convert back. Numeric result changes cast the existing body
  to the new result type and adapt callers and result predicates back.
  These conversions can change precision and introduce runtime guards.

The planner rewrites all direct call sites, including nested and recursive
uses. It introduces ordered `let` bindings when an argument evaluation
would be dropped or reordered, or a new conversion might fail before the
original evaluations finish. An optional replacement `body` already uses
the new signature, including any recursive calls.

Attached test inputs, property predicates, preconditions, postconditions,
loop invariants, public export descriptors and their local contract pins
move together. Old expected results and recordings must still validate.
A still-referenced removed parameter is an error. Tests and guarantees
remain attached under their original IDs. Launcher policy pins never
change. An updated guarantee or public interface can therefore require
a separate policy decision before publication.

### Prune

Remove only unused functions, typed constants and shared type definitions.
Use explicit `roots` to supplement public exports. Without either, an
explicit `ids` list is required. With `ids`, every selected declaration
must be unused and no retained binding can reference it. This permits
removal of an entire dead recursive component in one step.

## Impact, identity and authorization

Previews include the ordinary [semantic diff and cache observations](0031-batch-review.md).
The separate `affected` page covers the union of the old and new reverse
closures, including tests and contracts with no cached evidence. It
marks changed bindings and separate compilation candidates and lists the
export names whose targets or guarantees are affected. If any export is
affected, compare `previous_public_interface` and `public_interface`.
Transitive dependence can change observable behavior while leaving both
the public interface and the caller's object unchanged.

The two pages share `limit` and `offset` and have independent `next`
offsets. The graph-based counts stay stable for a pinned review. Cache
observations are taken before candidate verification and can change on
later requests. `steps[].analysis_stats`, `staging_stats` and
`verification.stats` account for distinct phases. Reuse never counts
as execution. Use `summary_only: true` to omit both pages and cache
inspection.

Keep explicit identities for moved subtrees before applying ordinary
[expression alignment](0042-expression-identities.md) to remaining sites.
A wrapper around an entire capture gets a fresh ID. The moved capture
retains its own. A selected operation replaced with a helper call keeps
its root ID. A copy cannot take the original occurrence's ID twice.
For alignment conflicts, derive a seed by hashing the encoding of
`[1, function_uuid, old_revision, new_revision, old_binding_data]` in the
`refactor-expression` domain. Assign `NodeID::named` from the encoding
of `["graphc.refactor-expression/1", seed, path]`. Newly created helpers
start with the ordinary initial occurrence IDs.

`preview` and `verify` both default to true. To stage directly, set
`preview: false` and supply `tx`. Every change checks the selected
underlying tools, specification access, reference closure, changed
types, predicates, tests and public exports. Verification runs the
launch policy on the whole candidate. A failing report has `ok: false`
and `staged: false`. No change reaches the draft. Use `verify: false`
to author a draft that still needs new obligations. It cannot skip
the publication gate. Native tests run only in the worker and external
calls can only consume explicit replay data.

A successful preview can be staged using [`graph.stage_review`](0035-staging-a-review.md).
A cross-session client can replay the same steps, verification choice and
equivalence setting with `if_review`. The ordered operation digest is the hash in domain
`refactor-plan` of the encoding of `[1, {"steps": steps, "verify": verify}]`.
When present, the optional `equivalence` field joins that inner object and
the gate runs even when policy verification is deferred.
The hex string of the plan digest is the single operation in the ordinary
review digest.
This pins the branch, base, semantic input and output and all touched
binding data. A review of a draft can only be staged by handle in that
draft. Replay recomputes permissions and validation on a fresh fork.
Only `graph.commit` can publish after authorization against the original
base, full verification and a head comparison.

With a [selected tool catalog](0038-selected-tools.md), refactoring
requires `graph.mutate` or `graph.remove`. Pruning needs `graph.remove`,
the other actions need `graph.mutate`, and extraction additionally needs
`graph.create`. Advertise only available actions. A session can select
`graph.stage_review` with `graph.refactor` or with both batch tools.
The replay path still requires the corresponding operation.

## Compatibility

The CLI accepts `steps` through `graphc preview` and `graphc apply`.
One-shot commands manage the transaction themselves. Apply returns
the staging report under `refactor` alongside the publication report.
Existing `changes` requests and review identities are unchanged.
These are additive operations on wire version 2. They create ordinary
GraphC nodes using existing syntax, dependencies and binding data.
No stored query key, schema, execution ABI, worker protocol, semantic
version or artifact format changes. Structural group keys and refactoring
review hashes use the versioned domains above.
