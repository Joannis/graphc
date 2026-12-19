# RFC 0109 — Checked structural recursion on bounded variants

## Decision

Semantics 19 adds `["node_count", tree]` for recursive variants. It returns
the number of live preorder rows, including the root, as an i64. The
checked layout already stores this span. The worker ABI and padding
stay unchanged. The type checker rejects flat variants and arrays.
A package using this operation, including inside another constructor or
a contract, requires version 19. Existing operations retain their minimum
versions. Type, MLIR, contract, SMT, test and certificate queries advance
to revisions 13, 11, 16, 13, 14 and 3.

For a direct self-call of a pure inline function, use strong induction
on the first recursive variant parameter. On the active path require
the actual child span to be strictly smaller than the original span.
Check definedness of the arguments and coverage of the original
precondition. Only on that restricted path may the call use a return
satisfying the same postcondition. A call may change other arguments.
The proof of the body covers all canonical inputs under the precondition.
There is no induction hypothesis on a nondecreasing call or at the
smallest span. Every guard is an obligation. A satisfiable violation with
hypothetical returns is reported as an abstract checkpoint with status
`unknown`. It cannot discharge verification.

Do not write a self-assumption into the graph. That would make a query
cycle. Only the local symbolic problem contains the induction hypothesis.
Other direct callees need ordinary established assumptions. Exclude
mutual recursion, stateful calls, instance derivations and the combination
of loop and structural induction in one proof. A recursive subject adds
at most capacity minus one frames to its ordinary depth. Both the verifier
and an exported SMT plan check the total against the worker limit.
Report the measure and parameter in verification details and the SMT
summary. A caller depends on the reestablished statement and depth.
A replacement with different execution order can preserve that result
while invalidating the implementation proof and its portable certificate.

## Independent check

The [small decision checker](0106-tree-certificates.md) does not assume
the solver's induction rule. It retypes the closed program, checks descent
and preconditions at self-calls, and unfolds actual bodies. Small tree shape
splits often decide a branch without expanding a dead recursive call.
Unresolved branches are expanded under the existing work and depth
limits. Exhaustion cannot establish a theorem. Cyclic proof assumptions
remain invalid.

[Regression coverage](../../tests/Integration/structural_induction.py)
combines an accumulator with the measure in the second parameter, two
recursive calls per node, a failed descent check, a failed precondition,
incorrect aggregation, summary reuse, worker evaluation and independent
proof transport.
