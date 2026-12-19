# RFC 0134 — Validate worker byte input, static text and captured output

## Boundary

Translation query revision 6 extends the native `llvm_ir`, `object`
and `backend` stages to inline programs with input or output. Preserve
the [existing comparison](0127-object-validation.md) of the returning
lanes and first guard reason. Start at the actual effect-specific worker
entry with a shared symbolic input, its length in the worker range,
disjoint input and output slots, and a fresh output buffer of
`MaxOutputBytes`. Check the wrapper initializes the cursor. Propagate
the regions through direct calls. Compare the output length and all
reported bytes on success. A guard discards captured output, as in the
worker. An invalid address on any path precludes proof, even if a later
guard would prevent publication.

The input size and contents use the same domain as the symbolic
semantic evaluator. Track a separate arbitrary output index through
every guarded store by either interpreter. Every in-range output index
must have been written and its last byte must match the source's
output at that index. The index is unavailable to the program. This
covers all reported bytes without enumerating the output capacity.
An invalid access or unreadable result produces an unresolved input
or an unsupported operation. On a concrete difference report the lengths
and, for equal lengths, the index and both bytes. Minimize the witness
using the ordinary input and proof-index selector.

## Interpreters

Run the LLVM entry, including wrapper branches, with the existing CFG
interpreter. Pointer provenance survives addressing, merge and calls.
Reject incompatible origins, arbitrary integer conversions, ordered or
volatile accesses and excessive alignment assumptions. The only permitted
globals are immutable private byte arrays. Handle folded constant offsets
and checked little-endian transfers.

On AArch64 pair page and low-address fixups only for the same private
literal and addend. Verify the relocation kind, opcode, displacement
and read-only section. Support paired positive Mach-O addend records.
On x86-64 validate RIP-relative references before loading a constant or
forming its address. A write to only the low byte or word of an opaque
pointer leaves just those overwritten bits accessible. No pointer can
be reconstructed from the result. Prove the bounds of symbolic byte
addresses. The static object model trusts normal placement and direct
linking of immutable sections without rewriting their contents.

Limit expanded output stores to 128 KiB. Preserve existing instruction,
path and loop limits. A bounded auxiliary check can discard a path only
when its intersection with the requested input domain is unsatisfiable.
An inconclusive pruning attempt keeps the path and prevents caching the
analysis. Solver work is charged to the verification query.

[Mutation tests](../../tests/Verification/Translation.cpp) change the
literal under a constant-size output and change a strict read guard.
[Integration tests](../../tests/Integration/io_validation.py) cover
calls, loops, independent byte and length differences, equivalent
segmentations, UTF-8, zero bytes, binary output, three CPU triples,
two optimization levels, policy enforcement and incremental replay.
