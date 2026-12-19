# RFC 0101 — Fixed products on Metal and WebGPU

## Row layout

Extend [RFC 0087](0087-gpu-kernels.md). Use one independent GPU invocation
per row. Accept scalars, fixed arrays and inline records with all numeric
leaves of the same type, i32, u32 or f32. Preserve the 64-word limit on
the complete argument row and on the result. `graph.compile` returns the
`graphc.kernel/2` layout alongside `gpu_mlir`, `metal` and `wgsl`.
It gives the expanded interface, scalar, per-argument `input_words`,
`output_words` and `requires_cpu_check`.

Each argument has a separate 32-bit storage buffer. The last buffer holds
the result. Pack each row contiguously in GraphC field order, recursively
using array index and sorted record keys. Row i starts at i times that
buffer's word count. Use two's complement or IEEE binary32 bits. Provide
exactly the same number of rows in all buffers. The single-word layout is
unchanged. WebGPU uses 64 threads per group, rounding up and checking the
output stride before loading anything. Dispatches from the standard host
are limited to 256 rows.

## Lowering

Keep the row indexing arithmetic in the verified MLIR GPU module. Its
`graphc.output_words` attribute defines the output stride. Generate a
scalar SSA value for each product leaf. Support constructors, access,
updates and selection, plus static indices and folds unrolled for up to
64 steps. A static i64 expression may supply a length, induction variable
or subscript. A dynamic or out-of-range access is rejected. This lets
unrolled higher-order array transformations and pure differentiated
functions use the same device path as hand-authored kernels. GraphC
checks source and derivative provenance before execution.

Bump `gpu_mlir` and both shader queries to revision 2. Limit expansion
to 4,096 visits and 4,096 emitted primitive operations, 128 expression
levels and 32 call levels. No implicit mixed precision, unchecked dynamic
access or unsupported operation is introduced.

## Worker protocol

`graphc.metal/2` adds `threads`, `input_words` and `output_words` to
the isolated request. Check the worker revision, number of buffers, strides,
sum of widths, lengths and range of every input before device allocation.
Read exactly `threads × output_words` words in the bounded reply.
Reconstruct typed results on the supervisor side. Require CPU agreement
over every floating product, even when the caller requests ordinary
`metal`. Keep CPU observations and shader identities separate. A raw WGSL
consumer must enforce the same floating-point comparison.

`api.gpu` exercises a 256 × 64 transfer, a conditional record update
with a captured lambda and a generated reverse gradient of a squared
residual. Compare against native workers, analytic gradients and real
browser dispatch. `runner.protocol` rejects malformed requests before
creating a Metal device.
