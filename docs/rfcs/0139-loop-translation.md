# RFC 0139 — Validate runtime-sized traversals by induction

Status: implemented for CPU LLVM IR. Extends RFCs 0093 and 0134–0138.

## Decision

Use an inductive cut for an original CPU function ending in an `each` or
a `fold` whose declared bound exceeds 64. Leading strict bindings are
allowed. Keep ordinary finite expansion for small folds. The independent
functional verifier, executable iteration limit and the worker are unchanged.
Translation query version 11 includes the cut implementation. Proofs report
`induction.kind`, `state_words` and `limit`.

## Relation

Evaluate the source, count guard and initializer in order. At a loop head,
let the index range from zero through the checked count, inclusively. State
at zero is the seed. At other indices quantify every canonical state, with
opaque descriptors in place of arena contents. Establish canonicality for
the seed and successful successor. A step takes place only below the count.
It has to advance exactly once, with the specified state, or fail with the
same first guard. A normal exit returns the current state at the count.
This covers empty collections, early failure and the upper endpoint without
assuming any input length distribution or unrolling a fixed prefix.

The LLVM validator locates a single natural loop in the directly entered
implementation. It requires the complete simultaneous phi vector to match
both incoming edges. On the forward edge prove zero and the seed, then
replace the vector with arbitrary index and state. SSA dominance preserves
the other live values. Forget private scratch contents and keep the result
frame inaccessible. Suspend at a backedge only after checking all phi values.
Entry and backedge predicates on the two sides must coincide, as must
returns, guards, definedness and the reported output.

The ordered helper trace includes any active operations before the head.
Check its prefix length on entry and every call, argument and arbitrary
reply through one step or exit. Run lexical cleanup only on actual exits and
release an old owner on each step when required. An empty initial sink may
have an arbitrary bounded prefix on later iterations. Track one arbitrary
byte, including overwrites in the prefix, compare the cursor and require all
reported bytes initialized. These obligations hold at both backedges and
successful exits.

## Limits

A satisfiable mismatch on arbitrary state may be unreachable. Return
`unknown` without a fabricated worker replay. Unsupported control flow,
nested runtime traversals, missing cut points and prefix output cannot
authorize an executable. Proof concerns the translation of the traversal,
including its calls. The runtime, adapters and functional adequacy of the
source remain separate review obligations.
