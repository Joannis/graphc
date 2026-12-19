# RFC 0106 — Portable proofs for bounded recursive values

## Decision

Extend the [portable decision calculus](0098-certificates.md) to
[recursive variants](0082-variants.md) with an explicit node capacity.
The subject and its reachable callees must still form an acyclic program.
The change concerns the data a proof can quantify over. There is no
induction rule for recursive calls.

Keep the theorem and certificate envelopes, variable ordering and decision
rules. Bump certificate queries to revision 2 because the previous
unsupported result can change. A recursive input uses the physical lanes
of each row in preorder. Use the existing compact discriminant, then an
unsigned span of bit width `bit_width(capacity)`, then the nonrecursive
payload lanes of every case. The span includes the node itself. Literal
words are range checked by the type checker before compression.

## Domain

The checker builds a Boolean predicate for each possible subtree at
row i of length n. Work backwards from the last row. Check the header
tag, active payload types and zeroed inactive fields. Start a prefix just
past the header row. For each required child, extend the prefix by any
already checked subtree beginning at that position. The final length must
match the header span. Require a complete tree beginning at zero and a
zero suffix. This rule independently checks finite preorder encodings.
It never assumes that a child at the same or an earlier row was valid.

Constructors concatenate whole child subtrees. Check each partial sum
with an extra bit before narrowing to the span width. Projections guard
the tag, skip earlier child subtrees in field order and clear all rows
after the selected subtree. Bit-vector multiplexers implement offsets
when they are symbolic.

## Case reduction

For at most one top-level argument with at most 32 possible shapes,
enumerate shapes in sorted tag order. Each shape fixes tags, spans and
zero padding. Build a guard equating the original input bits to every
substitution. Leave active payloads symbolic. Require a decision proof
that the disjunction of those guards covers the separately constructed
canonical domain. Even an implementation error that skipped a shape
cannot discharge that requirement. A constant condition in a split
selects only the live arm and preserves the condition's definedness.
Unite the applicable preconditions and violations using the respective
guards, then restrict both results to the canonical inputs. Larger
shape sets and other arguments keep symbolic offsets.

The earlier work, input, decision and file limits still apply.
The producer command accepts the launcher's `--solver-ms N` and
`--solver-rlimit N` options for its prerequisite contract check. This
also allows reuse when an existing proof uses a nondefault budget. The
checker reconstructs each step with local decision identities. A proof
about one tree capacity cannot authorize another type or a changed body.

[Direct circuit tests](../../tests/Verification/Certificates.cpp) compare
all 4,096 encodings of a three-row Boolean tree with the six valid values
and the exact counterexamples for a child swap. They also check overflowing
constructors and invalid projections without a solver or proof producer.
[Transport tests](../../tests/Integration/tree_proofs.py) exercise a larger
tree, symbolic offsets, isolated export and checking, a newly pinned false
claim and a fresh derivation.
