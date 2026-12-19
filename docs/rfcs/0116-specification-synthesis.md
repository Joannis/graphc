# RFC 0116 — Specification and abstraction synthesis

## Observation and proof

`graph.synthesize_spec` reads a pure, call-free local function with at most
eight Boolean or signed 64-bit arguments and a scalar result of either type.
The tool evaluates a small deterministic table of ground observations. It
tries constants, projections, comparisons, logic, extrema, integer arithmetic
and modular quadratic interpolation, including cross terms. Unsigned arithmetic
implements wraparound during interpolation. Distinct polynomials can denote
the same modular function. The table has no authority over the result.

The tool fits at most 16 models, proposing up to eight for verification on
the entire type domain. Each relation fixes the return value by equality.
The existing adequacy query checks that the relation is determinate, including
definedness, satisfiability, existence and uniqueness, and optionally implication
of an independent `intent`. Next, the contract verifier checks the actual body
against the relation. Finally, the policy verifier checks the whole proposed
view. A sample fit, a partial relation, an unknown answer or inadequate
evidence cannot produce a change. A witness describes where a hypothesis
failed. Inference describes existing behavior. Approval still requires
judgment about whether that behavior is desirable.

## Shared implementations

The transient pattern identity in `stdlib.find_missing_capabilities` advances
to `library/pattern/2` to abstract Boolean literals alongside integers, while
preserving constant references and opaque aggregate payloads. These identities
are discovery hints only. No stored evidence or graph schema changes.

`graph.generalize` accepts two to eight local subjects. Compare the source
trees in stable UUID order. Preserve operations, attributes and parameter
types. Replace a varying scalar literal by a new argument. Repeated columns
of equal values across all subjects use a single argument. At most 64 sites
and eight final parameters are allowed. A shared column is one possible
abstraction. Correlation in samples does not imply a law.

Lift an existing example per source into a normal unit test and construct a
concrete call at each binding on a detached fork. Require full-domain
equivalence of every proposed caller and original using the existing
cross-snapshot checker. Infer and verify a relation for the **generalized**
helper, including parameter combinations outside the lifted examples. The
identity of the helper depends on its typed descriptor and generalized body.
The identity of a new contract depends on subject and predicate, independent
of a particular proof run. A conflicting existing identity stops the operation.

By default, leave every original intact. With `replace`, offer guarded
caller mutations. With explicit `bind_contracts` as well, derive a link to
the new checked helper in each affected direct contract's assumptions. Keep
the original predicates, subject and prior dependencies. This last change
requires specification authority and may invalidate pins. Enforce ordinary
implementation access on the other edits, including protected assertions.
Verify summary dependencies, callers, tests and launch policy on the linked
snapshot. Return the authority decision. No returned edit has been staged
or published. The ordinary batch and commit checks remain mandatory.

[Integration cases](../../tests/Integration/inference.py) cover an unobserved
exception to a sampled pattern, a conflicting intent, integer overflow,
Boolean families, shared columns, caller proof dependencies, stale edits,
fresh versus warm evidence, execution and a semantic library proposal.
