# RFC 0087 — MLIR GPU kernels and isolated device execution

## Decision

An accelerator entry maps independent argument rows to output rows. No
order across rows is observable. The typed graph stays authoritative.
The `gpu_mlir` query (revision 1) expands a bounded pure call graph, emits a
`gpu.module` with a `gpu.func` kernel, and parses and verifies it with
upstream MLIR. The module retains the root UUID and scalar type. Each lane
uses `gpu.global_id` to read one element of each input memref and store one
result. The `metal` and `wgsl` queries (revision 1) translate the verified
GPU operations to device programs. None consumes agent-provided shader
text. Query dependencies include every expanded callee. A CPU object or
timing observation supplies no GPU performance evidence.

The fragment supports homogeneous i32, u32 or f32 rows of arity 1–8.
WebGPU supports up to seven inputs with the default eight storage buffers.
Supported operations include literals, arguments, lets, direct calls,
addition, subtraction, multiplication, bitwise operations, comparisons
and selects. Calls are bounded to 32 levels and 4096 expanded operations.
Reject recursion, host calls, task groups, storage, explicit assertions,
division, user-supplied triples and other unsupported constructs. Integer
arithmetic uses unsigned 32-bit words with wraparound and explicit signed
reinterpretation for comparisons. This permits speculative evaluation of
both sides of a select. Floating-point source is a candidate computation.
Do not equate device rounding, overflow, subnormal or contraction behavior
with GraphC host semantics. Always execute the CPU version and require
row-for-row agreement for f32 on Metal. A raw shader consumer has the
same obligation.

## Execution

`graph.execute` defaults to CPU. `device: metal` requires a working Metal
device. `metal_checked` additionally requires CPU agreement on integers.
Report the actual device, shader digest, row and threadgroup counts and
whether a comparison ran. Reject divergent batches as a whole. A failed
device request never silently switches to CPU.

On macOS only the isolated `graph-runner --metal` child creates the device,
compiles the shader and submits commands. It uses the inherited supervisor,
clock deadline, resource ceilings and worker identity. The optional driver
cache can encounter EFBIG under the zero-file-size limit. Ignore SIGXFSZ in
this child only, leaving the limit intact. macOS process resource limits
do not sandbox the system GPU driver. Metal, the OS compiler and driver
remain trusted. The Linux native worker's syscall filter is unchanged.

The bounded `graphc.metal/1` request is canonical GraphC binary data.
It carries format, worker fingerprint, generated source and one array of
32-bit words per input column. Validate arity, shape and lengths before
allocation. Dispatch exactly one thread per row, up to 256. The reply
contains format, worker, device, threads, group width and words, or the
ordinary worker error. Revalidate it before returning typed values.

WGSL exports `graphc_map` with storage buffers in group 0, argument
columns in order and the result column last. All columns have the same
nonzero number of 32-bit words. Dispatch ceil(rows / 64) groups along x.
Extra invocations return before reading any inputs. The integration test
uses a standalone browser process. Run `tests/Integration/gpu.py --bin
build/dev --require-gpu` on a Metal host with Chrome to require both live
backends and compare their outputs with CPU execution.
