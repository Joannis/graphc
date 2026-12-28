# RFC 0092 — Discovery of checked inductive and intermediate facts

Status: implemented.

`graph.discover_invariants` proposes annotations for a closed graph. A contract
supplies the requested precondition and exit guarantee, independent of any
current checkpoint. A function can instead receive proposed predicates.
Read-only memory follows the same modeled fragment as contract verification.
Calls, mutable arenas, task groups and external I/O are outside this search.

Find one unconditional outer fold or each with the existing induction selector.
Generate recurrence templates from the seed and step, including constant and
affine updates, conditional counter bounds and simultaneous record fields.
Also try lifting a requested result relation to the checkpoint. Specialize a
direct loop relation to its exit count when possible. All such rewrites are
hypotheses. Integer overflow, partial operations and zero trips use the usual
graph semantics. The search is incomplete and bounded to 1–32 probes (default
16) and at most eight additional typed hints.

For non-loop expressions, try candidate equalities, inequalities and branch
alternatives. A one-based `site` selects an intermediate expression without
lexical dependencies. It is analyzed as a standalone expression over the same
inputs and precondition. No enclosing branch assumption is introduced.
Only a root proof produces a contract proposal.

Each `invariant_candidate` is an independent query parameterized by function,
site, precondition, checkpoint, exit predicate and verifier environment. The
existing symbolic checker requires an inhabited domain and checks initiation,
step, exit and operation guards. A satisfiable refutation of an annotation
may be an unreachable abstract checkpoint. Discard such candidates without
attaching a concrete counterexample to the program. Unknowns cannot establish
a fact and budget-dependent results are not reusable.

A discovery may establish a checkpoint without proving a requested exit.
Return partial facts and no proposed change in that case. Proposals create
a separate claim. Graph authorization, review and ordinary verification apply
before acceptance. No discovery result itself counts towards a commit policy.

## Modular recurrence templates

Revision 2 of `discover_invariants` and `invariant_candidate` generates
typed expressions for all signed and unsigned 8, 16, 32 and 64 bit
accumulators. It also checks record fields with different widths in the
same loop. The induction count remains an i64. When a step adds a fixed
delta, cast the completed iteration count to the accumulator type before
multiplication. The proposed sum has the same modular arithmetic as the
original sequence.

For a step that adds or subtracts `2 * i + 1` at zero-based position
`i`, propose the seed plus or minus `n * n` after `n` iterations. Cast
the count to the accumulator width before squaring. This candidate goes
through the same initialization and step checks as every other template.

For a sum of the loop positions, evaluate `n * (n - 1) / 2` in i64
before the cast. The maximum legal loop bound keeps this product within
range. Narrowing the product before division could discard a required bit.
An optional increment can wrap past its initial value, so proposed order
bounds still need independent proof.

The [inference test](../../tests/Integration/invariants.py) stages the
resulting claims, checks the exit relation with the ordinary verifier and
compares fresh and warm artifacts. It also rejects a widened postcondition
that loses the original eight-bit wraparound.
