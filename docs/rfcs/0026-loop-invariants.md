# 0026 — Inductive verification of a bounded fold

Accepted for one outer loop. This adds an optional field on contract nodes.
The executable graph, worker protocol and [fold semantics](0015-local-values-and-folds.md)
are unchanged.

## Authoring

For a function with one i64 argument and this body

```json
["fold",16777216,["arg",0],0,["add",["local",0],1]]
```

a contract can establish that the loop returns its iteration count.

```json
{
  "subject": "57000000-0000-4000-8000-000000000101",
  "contract": {
    "requires": ["and",["ge",["arg",0],0],["le",["arg",0],16777216]],
    "ensures": ["eq",["result"],["arg",0]],
    "assumptions": []
  },
  "invariant": ["eq",["local",0],["local",1]]
}
```

The optional Boolean `invariant` sees the accumulator in local 0 and the
number of completed iterations in local 1. In the step this count is also
the next zero-based index. Arguments and declared input bytes are in scope.
For writers, `output_length` and `output_byte` refer to the full output of
this invocation so far. Lexical values outside the fold, `result`, calls,
assertions and emission are unavailable in the annotation. The executable
step retains its ordinary lexical scope.

The function must contain exactly one outer fold in a strict position. For
example, a fold can follow a guard, provide a let binding, or compute an
operand. A loop inside either arm of an `if`, two outer loops, or no loop
is unsupported. Folds nested within the selected loop and folds in
predicates still require ordinary expansion. Without an invariant the
existing limit of 64 iterations per expanded fold remains in force.

## Obligations

Let `c` be the runtime count, `k` a symbolic iteration index, `a` an
accumulator and `p` the bytes already written. The verifier checks a
nonempty input domain and precondition safety as in
[contract verification](0006-contracts.md). Its violation query includes
all three phases below.

1. **Initial**. Check prior expressions, the count bound and the initial
   value in execution order. Establish the definedness and truth of
   `I(0, initial, initial_prefix)`, including when the count is zero.
2. **Step**. Consider arbitrary well-formed `a`, any output prefix `p`
   within [capacity](0023-output.md) and `0 <= k < c`. On paths where
   `I(k, a, p)` is defined and true, check one complete step. Check
   guards, callee preconditions and available output space, then establish
   that `I(k + 1, next, updated_prefix)` is defined and true.
3. **Exit**. At a valid checkpoint with `k == c` satisfying the invariant,
   replace the fold with `a` and retain `p`. Check the remaining expressions
   and the postcondition. The hypothetical step does not run on this path.

The typed binder constrains composite values to their canonical slot
representation. The count guard is an unsigned comparison against a maximum
of 16,777,216. A negative signed count fails it and a valid step cannot
overflow the index. The verifier assumes no relationship between an
arbitrary checkpoint and the initial state beyond the invariant, input,
outer values and type constraints. This can require a stronger invariant
even for zero trips.

The checkpoint constraints guard the step and exit paths **only**.
Asserting them globally could hide a failed initiation under an inconsistent
invariant. A false or undefined predicate at the initial state must fail even
if no checkpoint satisfies it. A defined invariant at one iteration must
also be defined at the next. With these obligations established, finite
induction covers each executed iteration. Formula size depends on the body,
predicates and nested expansions, independently of the outer limit. Existing
size and solver budgets apply.

## Evidence and failure

The definition of the public theorem remains the subject and the complete
`contract` object, including assumption identities. A change to `invariant`
changes the local revision, the verification key and the formula query.
The query must validate the new proof before a caller relying only on the
same theorem and call-depth guarantee can reuse a prior result. An
[export](0024-public-exports.md) pinned to the exact contract revision
still requires an explicit update. The implementation and empirical tests
have no dependency on the proof annotation.

Changing or deleting an existing invariant requires specification access.
A semantic diff reports `invariant` and flags possible weakening. Older
readers reject annotated payloads. The solver and formula environments
record induction revision 1. The [SMT-LIB bundle](0021-smt-replay.md)
retains its two checks, including all induction obligations in `violation`.

A satisfying violation is an abstract model. The reported status is
`unknown`, never reusable. The witness includes `phase` and a source
location. Step and exit models include `count`, `index`, `state` and, for
writers, `prior_output_length`. A reachable execution may never visit
that state. Inspect the invariant as well as the implementation. Solver
resource limits, unsupported placements and false premises cannot produce
a proof.

[The verifier tests](../../tests/Verification/Induction.cpp) check
initiation, preservation, exit, shared capacity, typed accumulators, SMT
replay and dependency behavior. The [Base64 agent](../base64.md) uses
this feature to verify its top-level size and safety guarantees. Its
[proof index](0033-proof-index.md) checks every output group as well.
