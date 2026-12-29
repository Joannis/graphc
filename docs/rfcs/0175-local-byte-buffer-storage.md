# RFC 0175 — Stack storage for bounded local byte buffers

The `--local-byte-buffers` preview flag with `-O3` or `-Ohost` can put a local
byte buffer's payload and length in its activation's stack frame. The first
implementation covers `let`-bound `alloc bytes` with a literal capacity of
1–32 bytes and checked implicit cleanup. It only admits direct `length`, `capacity`, `at`,
`put`, `push` and `clear` uses of the owner or its direct `mut` loan. An owner
or view passed to another operation uses ordinary arena lowering.

Count every append in the lexical body, including both arms of conditionals.
Use the arena if the bound exceeds capacity or an enclosing owner is mutated
in a loop. A buffer scoped inside a loop can be promoted independently of the
enclosing loop's trip count. Reserve the slots in the entry block and reset the
logical length at each allocation site execution. A function can request at most 256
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
artifacts. The MLIR and translation recipes advance to 15 and 14 respectively.
Dependent IR and object keys follow the versioned lowering dependency. The
implementation uses the existing graph format, arena layout and worker protocol.

## Translation validation

Lowering and the source reference use the same lexical eligibility plan.
The source reference models each selected buffer as a bounded sequence and
interprets its reads, writes and guards directly. Allocation, release and
other operations still have to match the ordered worker trace. This relies
on the arena granting a private buffer with the requested capacity on a
successful allocation and on eligible operations staying within that charge.

The LLVM interpreter independently checks allocation provenance, alignment,
bounds and initialization for every private stack access. The ABI scratch
frame has a separate provenance. Stores through private pointers and calls
that consume scalar values leave the worker trace checks in force. At an
induction boundary, slots written by the loop need to be initialized within
each step. An invariant byte table can retain its preheader values.

The object checker also models byte loads and stores through a bounded,
variable displacement within the current machine stack frame. A write to an
unused byte initializes it on the selected path. Reads require initialization.
The checker excludes spilled addresses, indexed stack accesses during machine
induction, and accesses outside the bounded window. Unsupported native
instruction and loop shapes keep the preview opt-in, even when the LLVM check
succeeds. On x86-64 Linux, both stages prove the indexed edit in the worker
differential suite. The read-only table loop has an LLVM proof with either
lowering and an object proof with arena lowering. The preview object contains
multiple machine loops, which the current induction checker cannot cover.

Use the [worker differential test](../../tests/Integration/local_byte_buffers.py)
to compare results, failure sites and arena accounting against arena lowering
and recompile independently to compare warm and fresh objects. Use
`benchmarks/local_byte_buffers.py --bin build/dev --workload WORKLOAD` for
interleaved `-O3` measurements. Each execution is checked against a Python
reference and the arena accounting is compared between profiles.

An Apple M4 Max with LLVM 22.1.8 ran 11 interleaved samples per arm from the
same `dev` build, at 500,000 records per workload. Peak RSS differed by less
than 0.1 MiB between profiles for each workload. Both profiles reported a
52-byte arena peak for every workload. The scanners allocated one buffer
per record for `decimal` and `packets`, and one table per input for `markers`.

The parser frame sizes below come from the emitted AArch64 prologues.

| Workload | Input | Median wall time, arena → stack | Median CPU time, arena → stack | Parser frame, arena → stack |
| --- | ---: | ---: | ---: | ---: |
| `decimal` parses fixed-width decimal telemetry | 2.5 MB | 330 → 156 ms | 320 → 140 ms | 720 → 736 B |
| `packets` checksums binary payloads with conditional width and a byte edit | 3 MB | 356 → 167 ms | 340 → 150 ms | 736 → 720 B |
| `markers` scans a stream with one read-only delimiter table | 2 MB | 181 → 100 ms | 160 → 80 ms | 704 → 672 B |
