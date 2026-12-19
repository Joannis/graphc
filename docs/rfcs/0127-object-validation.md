# RFC 0127 — Validate CPU object instructions against typed semantics

## Decision

Extend `graph.validate_translation` (query revision 3) with `stage`.
The default `llvm_ir` preserves [RFC 0093](0093-translation.md).
`object` compares the source graph directly with the emitted relocatable
machine code. `backend` requires both questions independently and returns
the evidence digest for each attempted stage. Check the same candidate,
domain, typed calls, optimization level and target at both boundaries.
A changed child artifact invalidates the dependent check even if its caller
only imports the unchanged ABI. A caller in an unrelated closure has no
such dependency. An unknown subquery makes the enclosing report
non-reusable. The request never accepts arbitrary IR, assembly or objects.

## Machine model

Read the compiler query outputs using LLVM Object and MC. Accept GraphC
entry and implementation symbols, direct pinned calls and supported
constant references in little-endian AArch64 Mach-O or ELF and x86-64
ELF. Reject unexpected text relocations, conflicting definitions and
unsupported operand forms. Evaluate the worker entry with valid symbolic
slot values, opaque frame, stack and return addresses, and arbitrary
unspecified register data. Model little-endian reads, writes, status flags,
direct call frames, preserved registers, signed and unsigned operations,
scalar binary32 and binary64 arithmetic and supported vector transfers.
Account for the reserved Apple platform register, stack alignment, and
the narrower integer divide used by optimized x86 code. Compare all
returned bits, return versus guard and the first guard reason. An
unwritten output byte, possible trap, corrupted return path, unsupported
instruction or unproved loop cutoff cannot establish equivalence.

The validator bounds the decoded closure at 32 MiB and 131,072
instructions. It permits 65,536 visits, 4,096 branch splits, 96 pending
paths, 64 backedges per destination per frame, 2 MiB of memory transfer
work, and 32 KiB of modeled stack depth. These are analysis limits.
`modeled_stack_bytes` is the largest modeled displacement on explored
paths and carries no resource proof. The typed graph must satisfy the
same inline pure, acyclic, bounded-fold restrictions as IR validation.

## Arithmetic and trust

Try an overapproximation of disagreement using shared functions of
unsigned magnitudes and modular sign correction. A second check can
also retain the quotient and remainder magnitude bounds for nonzero
divisors. Floating add and multiply commute under round-to-nearest
ties-to-even in the solver's single-NaN semantics. Each possible
machine NaN encoding remains independent. Only unsatisfiability of the
relaxation is conclusive. Recheck all counterexamples against the exact
encoding. Charge each solver invocation. For unsigned constant division
by positive d, an alternate quotient floor(x M / 2^k) is used only if
M = ceil(2^k / d) and (2^n − 1)(M d − 2^k) < 2^k for the entire n-bit
domain. The added error is then less than 1/d, the smallest positive
distance to the next integer. Use wide exact integers for that check.
The identity x − (x / y) y = rem(x,y) is modular. Matching a previous
divide requires equality of the actual quotient and the relevant divisor
bits. If only k low divisor bits agree, only k low product bits can use
that identity. Retain the original multiply for the upper bits.

Trust the typed evaluator, supported instruction models, LLVM decoder,
solver, platform calling conventions, little-endian aligned worker
frames and default IEEE environment with masked exceptions and gradual
underflow. Assume direct symbol binding, valid stack space, and the
terminating failure callback. This check ends at the relocatable
artifact. Linking, helpers, hardware, scheduling, diagnostic site and
node labels, timing, browser and accelerator execution remain separate.

## Policy and validation

An operator may require either new stage with `graphc.policy/2`. Validate
the exact compile digest of every dependency used by that check. Reject
conflicts with reproduction evidence. Reproduction still covers the
whole snapshot. For a partially covered launch bind the rest of the
selected units to the snapshot before submitting the complete set of
pins to a worker. A restricted domain remains a restricted theorem.
No conclusions extend to unrelated units or other inputs. Use an
unrestricted rule when every input needs coverage. An object review
on a Metal execution also requires a comparison with the pinned CPU
reference.

[Mutation tests](../../tests/Verification/Translation.cpp) change only
the downstream artifacts. They check arithmetic, guard reasons, public
Boolean conversion, malformed objects and conflicting reviews.
[Agent tests](../../tests/Integration/backend.py) cover targets, solver
budgets, policy failures, caller reuse and cold, warm and uncached checks.
The [operand matrix](../../tests/Integration/backend_matrix.py) exercises
178 programs on every CPU triple at both optimization levels. Passing
this corpus does not imply support for arbitrary LLVM instructions.
