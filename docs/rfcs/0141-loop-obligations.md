# RFC 0141 — Separate loop preservation and output obligations

Status: implemented. Extends [RFC 0140](0140-machine-induction.md). Translation version 13.

## Decision

For a single traversal, check control coverage, initiation and all backedges,
then the returned frame and output. Refute the disjunction of violations
by checking the individual violations. An unsupported case, timeout or
failed relation leaves the whole translation unresolved. Report the first
unresolved `obligation` and the zero-based `update` or `lane` where applicable.
These diagnostics also survive program and policy queries.

Machine projections may propose a constant seed on a path selected by a
branch. Prove its equality with the source seed under the incoming path.
For preservation the full edge condition remains a conjunct of the violation,
even when its literals simplify the corresponding postcondition. One physical
location may be needed on several paths. Retain all the live-byte obligations
from RFC 0140. Signed comparisons after subtraction track the ordered operands
including overflow, independent of the sign bit of the wrapped difference.

## Output and arithmetic

Check the initial output prefix, the arbitrary previously written byte, the
cursor and all newly written bytes. Partition a query over possible emissions
and check the residual path too. This admits an existing prefix before a loop.
Select induction for sufficiently costly small folds as well as large traversals.
In the arithmetic overapproximation, a nonzero unsigned divisor bounds the
magnitude of its remainder strictly. The exact division still determines any
concrete counterexample.

## Validation

Compare LLVM and native objects at both optimization levels and all CPU
targets. Exercises include a constant on just one incoming path, a prefix
followed by conditional output, record accumulators, and object and IR
mutations. The induction hypothesis remains a single arbitrary traversal
step. Multiple simultaneous loops still require additional relations.
