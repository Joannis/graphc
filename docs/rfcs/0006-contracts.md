# RFC 0006 — Contract queries for acyclic pure functions

Accepted for the bit-vector subset. A contract node names a subject and contains
`contract.requires`, `contract.ensures` and an ordered array `contract.assumptions` of
contract UUIDs. The builder sorts the assumption IDs and rejects duplicates.
Predicates use [the same typed expressions](0004-executable-semantics.md) as functions,
with `["result"]` available only in the postcondition. They cannot call functions or
assert. A proof node contains just the UUID of its required contract. It requests
verification of that statement. No node can supply its own proof status.

## Meaning

The claim is that the precondition is well defined, and for each input meeting it,
evaluation is safe and the postcondition is well defined and true. GraphC also rejects
an empty precondition domain. Preconditions restrict the theorem. Calls made outside
the verifier do not implicitly check them at runtime. Use an assertion for an executable
guard. This initial verification assumes the compiler, solver and runtime implement
the documented semantics. It establishes no time, memory or external behavior bound.

We use Z3's [fixed-size bit vectors](https://microsoft.github.io/z3guide/docs/theories/Bitvectors/)
with the [SMT-LIB signed operations](https://smt-lib.org/logics-all.shtml), width 64,
and Booleans. Arithmetic wraps. Division and remainder have explicit guards for zero
and signed overflow, consistent with the lowering's restrictions on
[MLIR integer arithmetic](https://mlir.llvm.org/docs/Dialects/ArithOps/).
Each safety check records its violation only on the active path. Subsequent evaluation
excludes failing paths. Only selected branches contribute obligations.

Z3 checks the existence of a violation. UNSAT proves the obligation relative to these
assumptions. SAT without abstract calls or [inductive checkpoints](0026-loop-invariants.md)
yields a concrete counterexample, including
signed inputs, reason and the return value when available. SAT with abstract callee
results is conservatively unknown. The contract may allow values the implementation
never returns. Solver errors, resource exhaustion and timeout remain inconclusive.
A nonzero timeout and resource limit apply per solver check. Expanded expression
translation has a budget of 65,536 slots. Composite values and some operations
cost more than one slot. No independent proof certificates are emitted.

## Reproducible counterexamples

A satisfiable query can have many valid models. The same Z3 version on two
architectures selected different inputs for the page rounding example. A
model choice that varies across workers cannot be part of a reusable output.

The original `unsigned-lex-v1` selection rule orders arguments lexicographically in
declaration order. It orders Booleans with false first and integers by their
unsigned 64-bit patterns. The integer operations in the program retain their
signed semantics. Prefer zero for unconstrained inputs. First check whether
any smaller tuple exists. If one does, fix the bits from most to least
significant. An existing zero is already feasible. Choose a one only after
ruling out zero under the fixed prefix. With no abstract callees, the inputs
determine both the value and the first violated condition.

Selection uses [Z3 assumptions](https://z3prover.github.io/api/html/classz3_1_1solver.html)
and at most one probe plus one per input bit. All the probes share one
additional [timeout](https://microsoft.github.io/z3guide/programming/Parameters/)
budget and each keeps the configured resource limit. Solver statistics include
the probes. If selection runs out of budget or a probe is inconclusive, the
original SAT finding still refutes the property. The returned concrete model
has `canonical: false` and the observation is non-reusable. Abstract models are
also noncanonical and remain unknown. Solver failures never establish a proof.

[RFC 0033](0033-proof-index.md) extends this order with an optional proof
word after the executable inputs. The updated rule is `unsigned-lex-v2`.
The selection rule is part of the solver environment. The verifier source
stamp also changed. Older cached refutations cannot satisfy the new key.
The [capacity example](../../examples/capacity.py) fixes the program and
obligation UUIDs so two installations can compare the witness, evidence
digest and final snapshot even if they use different solver versions.

## Composition

[RFC 0046](0046-equivalence.md) extends the original one-contract rule.
Supply one or more proved contracts per direct callee. Cover every reachable
call with their preconditions and apply all applicable guarantees to a single
result. Calls on equal inputs can share facts about results and output slices.
The conservative approximation can miss true theorems. Reject cyclic assumptions,
unproved dependencies and excessive call depth. Recursive termination proofs are
outside this fragment.

The subject query reads the type-checked implementation. The caller proof reads the
callee's statement, signature, effects and validated proof outcome. A successful
outcome includes the statement digest and static depth bound. It excludes the
implementation trace, which belongs to the evidence key. Re-proving the same
guarantee at the same depth can therefore keep a caller green. This gives no
permission to reuse tests or inlined code on the same basis.

Solver version, logic, semantics, limits and seed are part of the proof-query
environment. The `critical` policy requires a proven contract on each function as
well as the default policy. The strength of a statement remains a specification
review decision. A trivial postcondition only establishes safe evaluation.
