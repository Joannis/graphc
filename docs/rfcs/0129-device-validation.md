# RFC 0129 — Validate GPU dialect programs and published device source

## Decision

Revision 5 of `validate_translation` adds five stages to the evidence
query in [RFC 0093](0093-translation.md). Inputs, optional candidate and
the typed precondition have the same meaning as the CPU stages. The
stages have no CPU triple override. The object of comparison is the
actual artifact read through a tracked query on the candidate.

| Stage | Independently evaluated artifacts | Entry behavior |
| --- | --- | --- |
| `gpu_mlir` | GPU dialect module | All admitted rows |
| `metal` | Module and Metal source | All admitted rows |
| `wgsl` | Module and WGSL source | All admitted rows |
| `metal_checked` | [LLVM IR and object](0127-object-validation.md), module and Metal source | CPU preflight before dispatch |
| `webgpu` | [Linked wasm](0128-linked-wasm.md), module and WGSL source | WebAssembly preflight before dispatch |

In the last two stages first prove the preflight against the same source
graph for the same domain. Reuse its tracked result. Propagate failure
or uncertainty at that boundary. Only then compare device computations
on the successful rows. A failed batch has no observable device output.
The live adapters continue to compare every returned row with the
reference. An unguarded stage must agree on every row including guard
failure. For example, a finite binary32 product can overflow, which
disproves unconditional equivalence to a graph with a numeric guard.

## Interpreter and trust

Validate a single typed GPU entry, its argument and result layout,
metadata, straight-line body and supported attributes. Reject memory
spaces, aliases, unrecognized operations and arithmetic flags outside
the model. A separate reader consumes the entire source of each shader,
including binding numbers, address spaces, workgroup shape, padding
guard, SSA definitions and stores. Neither interpreter calls the shader
generator to predict what the artifact should say.

An input column and output buffer are disjoint contiguous arrays of
32-bit words. One symbolic row covers arbitrary other rows because every
access must prove an address of the form `lane * width + k`, with
`0 <= k < width`, at the appropriate binding. Check every intermediate
address for wrap through the 8,192-row grid limit. Require exactly one
write per output word. Metal launches one thread per row. WGSL launches
whole workgroups of 64, so require return before access on padded lanes.

Compare the graph with each interpretation using the same canonical
frame. Model modular unsigned arithmetic with signed reinterpretation
for comparisons, and binary32 round-to-nearest-even, gradual underflow,
independent NaN encodings and separate operations. Output zero is
canonical on both adapters. In the supported fragment the sign of a
zero cannot change the observed result because the only floating uses
are addition, subtraction, multiplication, comparison, select and the
final store. Division and intermediate inspection of float bits would
invalidate that reduction. Do not silently extend it.

Trust includes the existing solver and graph model, MLIR reader, host
layout, allocation and dispatch protocol. A proof stops at device
source under those numerical assumptions. GPU compiler transformations,
driver, hardware, scheduling, floating-point conformance and performance
remain external. Reports always set `device_binary_checked` false.

## Selection and invalidation

When an operator requires translation, raw device output needs an exact
raw stage review for the selected kernel. A guarded proof cannot
authorize an unconditional shader. Require a `metal_checked` rule for
each Metal dispatch under such a policy, and a `webgpu` rule for every
WebGPU kernel. An automatic tensor placement can select CPU if a Metal
review is absent. Reject an explicitly requested unreviewed placement.
Preserve separate CPU object pins and wasm link pins. Check shader
digests again on the worker path and read the actual shader fields
from scalar and packed tensor browser manifests before publication.
A reference reviewed as part of a guarded proof can also support its
own backend. As in RFC 0127, a restricted proof only covers its stated
domain. A rule does not insert a runtime precondition check.

[Mutation tests](../../tests/Verification/DeviceTranslation.cpp) change
operators, bindings, addressing, attributes and published source.
[Agent tests](../../tests/Integration/device_validation.py) cover typed
products, overflow, the two guard paths, callee invalidation, unsupported
operations, per-kernel policy rejection and warm versus uncached results.
