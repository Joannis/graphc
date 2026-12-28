# RFC 0150 — Keep indexed proofs and translation checks portable across Z3 releases

The Ubuntu 24.04 toolchain provides Z3 4.8.12. Its C++ API lacks
`expr::update`. The library also exhausted the default solver budget
while verifying the bundled `std.math@2.4.0` maximum index, a conversion
from binary64 to i64 and optimized x86 floating-point and division
expressions. A catalog requires every release to verify, including
historical releases. Keep the original packages, contracts, solver
limits and proof policy.

## Indexed fold proofs

The [induction model](../../lib/Verification/Symbolic.cpp) checks
initiation, preservation and exit on the same symbolic inputs. The
[solver](../../lib/Verification/Solver.cpp) normally splits an indexed
proof on whether the arbitrary position equals the current loop index.
For a fold selecting the previous witness or the current index, record
the Boolean predicate that selects between them. If a resource-limited
check returns `unknown`, try one alternative partition. Check the
original violation under the predicate and its negation. Both checks
must establish unsatisfiability, including when a previous partition
proved one side. A satisfiable abstract checkpoint or timeout remains
inconclusive. Each attempt counts against its own unchanged limits.

Before trying the alternative partition, one resource-inconclusive partition
may also be retried with Z3's equivalent simplified violation formula under
the same guard, logic and limits. At most one such retry is allowed per whole
proof. No SAT, UNSAT or explicit timeout is retried by this step; all required
complementary cases must still prove UNSAT. The portable SMT formula is
unchanged, and the solver identity records the retry procedure.

This preserves the original array reads, slice base, bounds, guards and
exported SMT query. Directly expanding a conditional array read made
`std.math@2.4.0` minimum index and `std.collections@2.2.0` prefix search
exhaust the resource limit with Z3 4.16.0. No solver version selects a
different contract or an assumed lemma.

Preserve the two guarded paths at integer-only conditional joins. Collapsing
both paths to the incoming predicate is logically equivalent when neither
branch adds an obligation, but changes the solver's search on
`std.math@3.0.0`'s Result-valued maximum-index proof. Z3 4.8.12 exhausts
its default resource limit on the collapsed form. Elide these redundant
predicates only once symbolic execution has encountered floating-point
operations. The catalog acceptance test checks the original release pins and
compares ordinary verification with a fresh cache-disabled build.

## Translation validation

The [arithmetic check](../../lib/Verification/Translation.cpp) visits
applications bottom up. Reapply the same declaration to changed operands
to preserve parameters such as extraction bounds. Reject unsupported
term shapes from this shortcut.

Extend the [translation relaxation](0127-object-validation.md) to
floating-point conversions that round toward zero. Represent each
conversion by a function of its operand, distinguished by signedness,
floating-point sort and integer width. Keep rounding, range checks,
guards and hardware-specific exceptional results in the comparison.
The actual conversion is one possible interpretation of that function.
Only an unsatisfiable mismatch under this wider set of interpretations
can establish agreement. All other outcomes require the exact check.

For round-to-nearest, ties-to-even addition and multiplication, put
syntactically identical pairs in the same order before building the
symbolic comparison. This keeps swapped operands on the same solver
term. Solver-local IDs serve only to share terms within a query.
Retain the symbolic ordering for distinct terms that can denote equal
values. Subtraction, division and the independent choices of NaN payload
keep their existing semantics.

An optimized x86 conditional can reach an addition, a narrow unsigned
divide or a full-width signed divide. For a native integer check, split
on up to four return paths only when their disjunction appears as a
top-level conjunct of the simplified relaxed mismatch. Check the same
query under every path guard. Every mismatch must satisfy at least one
of them. A successful proof requires excluding disagreement
on all paths. Keep the combined exact query for counterexamples and the
original combined relaxation for larger disjunctions and floating-point
paths. An exact NaN guard can reintroduce the full floating-point
operation into a relaxed query. Preserve the construction order of the
original query so that unrelated operations, including optimized signed
division by a constant, retain their existing solver behavior. The solver
limits apply to each check and each check is counted.

## Counterexample selection

The [profile test](../../tests/Integration/pgo.py) compares a product
with a candidate that agrees on every training input. Finding a
counterexample is enough to reject that candidate. Reusing the
refutation also requires the first counterexample in unsigned
lexicographic order. A solver may initially pick a large assignment.

Try zeroing up to eight consecutive bits of the argument tuple, starting
at the most significant end. Keep the chosen prefix fixed. Accept a zero
block only if the current model satisfies it or the solver supplies a
satisfying model. If the block cannot be zero, choose its bits in order,
fixing a one only after proving that a zero is impossible. A block can
cross an argument boundary. Its significance follows the same tuple
order as individual bits.

Use the original selection deadline and count every probe. An
inconclusive probe leaves a valid, noncanonical counterexample that must
be recomputed on the next request. The recorded witness order stays
`unsigned-lex-v3`. The [witness tests](../../tests/Verification/witnesses.py)
compare signed and Boolean tuples with an independent minimum.

## Evidence and validation

The [query versions](../../cmake/QueryVersions.cmake) include the
symbolic source in contract, SMT, equivalence and translation stamps.
Translation checks also include their arithmetic implementation.
Solver identity and policy remain part of the relevant environment.
No graph, artifact, protocol or release format changes. An inconclusive
proof still supplies no reusable evidence.

The [memory tests](../../tests/Verification/Memory.cpp) prove a maximum
index across cold, warm and cache-disabled verification. Reversing the
comparison must invalidate the proof and produce an abstract step
counterexample. The tests replay the exported formulas. The
[translation tests](../../tests/Verification/Translation.cpp) change an
addition between a division and a truncation. The
[operand matrix](../../tests/Integration/backend_matrix.py) checks
conversion agreement and rejects a different result and a narrower
conversion domain. The [object tests](../../tests/Integration/backend.py)
cover the optimized floating-point expression and introduce incorrect
values on the narrow, full-width and non-division paths.
