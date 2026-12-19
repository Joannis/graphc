# RFC 0091 — Relational specification adequacy

Status: implemented.

Proving one body can hide an empty domain, an output left entirely free, or a
different, unintended implementation. Add a read-only `spec_adequacy` query on
a contract or proposed predicates and a function signature. Use GraphC's
checked predicates, definedness guards, slot validity and universal proof
index. Dependencies are the contract facet, subject signature, request and
solver environment. A new function body alone does not affect the answer.

For valid inputs x, let D(x) mean the precondition evaluates to true and let
R(x,y) mean a canonical result satisfies every postcondition instance without
failure. Check precondition and postcondition definedness, domain inhabitation,
existence of any accepted pair, ∀x in D ∃y R(x,y), uniqueness of y and whether
any valid result is forbidden. Separately test an optional expected property
on accepted pairs. Return two different results for ambiguity, uncovered input
for partiality and an allowed counterexample for a failed intent implication.

With influence analysis, solve for a single valid constant accepted at every
admitted input. Include the corresponding typed literal expression as a
reviewable example. For each argument, hold all other inputs fixed and ask
whether changing it between two admitted inputs can change the set of valid
outputs. A negative answer can also reflect a singleton domain. Ambiguity
may be intentional. Determinacy alone says nothing about the intended
algorithm, execution cost or whether the actual body realizes the relation.

Scope is pure, inline values. Budget exhaustion or unsupported formulas
cannot establish a property. Per-check status distinguishes incomplete
analysis from an actual witness. Budget-dependent unknowns and noncanonical
witnesses are excluded from memoization. This query cannot discharge a
`verify_contract` obligation or authorize a specification change.
