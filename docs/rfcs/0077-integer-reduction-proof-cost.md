# RFC 0077 — Proof cost for integer reductions

## Problem

The standard library specifies a left-to-right modular sum of four i32
lanes. A target implementation can use a pairwise reduction with a
different order. Under load, proving `std.math.sum4_x86_64` sometimes
exhausted the default timeout during the installation of a checked
application's dependencies. A timeout is inconclusive, which prevents
installation and gives the next request no proof to reuse.

## Decision

Enable Z3's `bv_sort_ac` parameter on the contract violation solver for
`QF_BV`. This lets the solver put associative and commutative bit-vector
operations into a common order before solving. Continue to submit the
complete violation formula and require an unsatisfiable answer. Keep
the precondition domain check separate and preserve its configuration.
The worker, graph, compiler, SMT export and solver budgets are unchanged.
The setting does not apply to floating-point or array logics. It also
leaves the implication, equivalence and generic theorem solvers alone.

Record the selected logic in `violation_bv_sort_ac` in the contract
query environment. Use revision 13 for `verify_contract` and
`verify_proof`. The existing source stamps also cover shared symbolic
code. Keep package identities, compiled unit keys, test recordings and
the application policy independent of this solver setting.

## Validation

Check the same pairwise reduction with a 10,000-unit solver limit.
Compare the initial result, warm reuse without a solver invocation and
a fresh check with caching disabled. Switching back to the normal solver
budget must produce a separate evidence key. With that budget, change
the final operand to repeat one lane and omit another. Require a refutation
and run its concrete arguments in the isolated worker. Retain the separate
exhaustion test that rejects inconclusive answers. The test uses a work
budget to avoid relying on a particular machine's wall-clock speed.
