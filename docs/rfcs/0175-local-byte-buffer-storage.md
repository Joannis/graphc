# RFC 0175 — Stack storage for bounded local byte buffers

The `--local-byte-buffers` preview flag with `-O3` or `-Ohost` can put a local
byte buffer's payload and length in its activation's stack frame. The first
implementation covers `let`-bound `alloc bytes` with a literal capacity of
1–32 bytes and checked implicit cleanup. It only admits direct `length`, `capacity`, `at`,
`put`, `push` and `clear` uses of the owner or its direct `mut` loan. An owner
or view passed to another operation uses ordinary arena lowering.

Count every append in the lexical body, including both arms of conditionals.
Reject an append to that owner inside a loop body or a count above capacity.
A buffer scoped inside a loop can be promoted independently of the enclosing
loop's trip count. Reserve the slots in the entry block and reset the logical
length at each allocation site execution. A function can request at most 256
bytes of extra fixed local storage, including length slots. Stop attempting
promotion after 8,192 visited expressions in that function. LLVM can further
scalarize the slots during object emission.

Keep the ordinary arena reservation, ticket and release. Their byte charges,
allocation count, allocation failure and cleanup stay observable. Other arena
operations can relocate the reservation without affecting the local payload.
Direct byte operations evaluate operands in source order before their checks.
`put` checks bounds before byte range, and failures carry the original source
site. The stack address never crosses a call or leaves the activation. The
same worker ABI and existing worker stack limit apply.

Task groups and functions with native capabilities use ordinary arena
operations, as do CPU profiles without the preview flag and other backends.
The preview profiles are 5 for portable CPUs and 6 for the current host.
Their target identity binds the runtime lowering, reproductions and cached
artifacts. The MLIR recipe advances to 14 and dependent IR and object keys
follow the versioned lowering dependency. The implementation uses the existing
graph format, arena layout and worker protocol.

The existing LLVM translation checker accepts the ABI scratch frame. It
reports `unsupported` for the extra local storage in preview artifacts, so
proof-required launches should use the existing profiles. Differential worker
execution provides the initial validation for the preview.

Use the [worker differential test](../../tests/Integration/local_byte_buffers.py)
to compare results, failure sites and arena accounting against arena lowering
and recompile independently to compare warm and fresh objects. Use
`benchmarks/local_byte_buffers.py --bin build/dev`
for interleaved `-O3` measurements on a fixed-width decimal parser. The script
checks each sum against a Python reference and reports elapsed time, CPU time
and peak RSS. The retained reservation means this is an optimization of
access cost.

On an Apple M4 Max with LLVM 22.1.8, 11 interleaved worker runs per profile
parsed 500,000 records (2.5 MB) with the same `dev` build. Median wall time
went from 657 to 363 ms and CPU time from 410 to 190 ms. Median peak RSS was
38.9 and 38.6 MiB, respectively. Both profiles reported 500,000 allocations
and a 52-byte arena peak. The emitted parser activation used 720 bytes of
stack with arena lowering and 736 bytes with the preview.
