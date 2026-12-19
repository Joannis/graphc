# RFC 0140 — Check native loop state through register allocation

Status: implemented. Extends [RFC 0139](0139-loop-translation.md) and
[object validation](0127-object-validation.md). Translation version 12.

## Scope

A single source traversal can occur under a condition, a strict binding or
a surrounding expression. Check the continuation on the actual exit.
Native validation reads the emitted object. Identify a candidate cycle in
the implementation and distinguish ordinary heads from rotated bodies.
For the latter, check the zero-trip bypass, enter only on a positive
count, run a step on each arrival, return its result on the final
iteration and check a backedge only when there is another step.
`induction.rotated` records the selected convention.

## Establishing the relation

Use a bounded copy of the interpreter at a forward arrival to suggest
locations for the index, unit-stride counters and source state projections.
Only equality of simplified terms suggests an initial value. The search
can see at most eight backedges within 4096 instructions per trial.
Repeated seeds can be distinguished by ordered spills or a second
trial with shifted register counters. Discard the trial observations
and replies. The actual interpreter still has to check every
edge. A wrong suggestion can prevent validation.

For every physical projection the base value at index zero must be the
original bits, by construction or exact term equality with the source
seed. A projected value must equal the corresponding successor on every
path reaching the cut again. For a state lane advanced by one or preserved
by the source, also establish the corresponding affine invariant at the
base and prove it inductive. This supports a shared counter and accumulator.

Track every read before a definition on any continuation from the head,
including exits. Preserve the union of those registers and individual
stack bytes at **all** backedges. Saved pointers remain indivisible. A
numeric scratch register can instead carry a fresh arbitrary value if its
numeric representation is preserved. Invalidate flags and arithmetic
hints. Check stack balance, call frame identity, the absence of partial
result writes, saved registers at return, the output prefix and the
ordered helper trace. Retain the ordinary instruction, pending-state and
object bounds. Limit the induction relation to sixteen distinct forward
arrivals and 64 backedge paths. Exceeded limits and inconclusive mappings
remain unresolved.

## Checks

The integration suite validates scans, conditional and consuming loops,
record accumulators, calls, owner mutation, output, empty and full-bound
inputs on all three supported triples at O0 and O2. Mutation tests alter
only the object-generation input after a proven LLVM result, including
an update which is correct for the first 1024 iterations and wrong
thereafter. All proof queries are independent of execution samples.
