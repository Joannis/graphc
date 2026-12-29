# 0181 — Automatic SIMD for native frames

For optimized CPU profiles, the compiler may pack independent i64 expressions
in a fixed-result frame into vectors. The graph, scalar function ABI, source
semantics, and worker boundary stay unchanged. No agent annotation is needed.
The compiler uses the target feature set. Portable objects must stay portable.
Use the widest eligible complete group and retry narrower groups or leave
individual lanes alone. Selection is static and deterministic.

Require a straight-line wrapper after inlining and simplification, simple
input loads before any output stores, and consecutive output slots. Match
only contiguous reads, constants and lane-wise integer operations. Check
every planned lane against the original scalar expression before emission.
Do not speculate through branches, effects, division or guarded operations.
Read all packed inputs before the first store even for overlapping frames.
Keep existing independent translation validation and policy checks. Structural
checking of a rewrite does not prove the final machine code.

Expose an optional graph.compile emit=simd report with the actual target,
lane counts and optimized vector operations. Reproduce the object digest
through the same pipeline. Bind both report and object to the pass source,
target and IR. Cache hits must not trigger profiling or worker execution.

## Selection and limits

A candidate may contain 2–256 output slots and at most 4,096 scalar
instructions before simplification. Work on a private clone. Discard
it if no complete group matches. Bound the depth and size of each lane
tree. Candidate operations are wrapping add and subtract, bitwise AND,
OR and XOR, and constant shifts with an in-range amount. Exclude IR
operations with poison-generating flags. Treat a repeated input as a
broadcast and a permutation of an entire contiguous interval as a
shuffle. Reject gaps and duplicate indices in a permutation. Preserve
each lane's constant. The remaining outputs use their original expressions.

Portable profiles use 128 bits. The host profile also permits 256 bits
on AVX2 or 512 bits on AVX-512F. The report describes the packing
decision and optimized LLVM IR. Instruction selection can split vectors
or combine operations. A fallback can still vectorize in LLVM. This
pass does not time variants during a build or change stored graph nodes.
Use graph.profile and graph.tune for empirical graph-level comparisons.

## Reproduction

Run tests/Integration/frame_simd.py with --bin pointing to the release
build. Compare two compiler builds using benchmarks/frame_simd.py with
--before and --after pointing to their binary directories. The benchmark
checks each row against an independent integer computation. It alternates
the two isolated workers and records nine measured windows after warmup.
Each window reports a median over seven batches of 131,072 calls including
worker synchronization. The zero-round control helps distinguish a case
already handled by LLVM from a larger expression that benefits from
packing. Report both latency and object size. Results are hardware-specific.
