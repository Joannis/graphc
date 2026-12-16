# 0023 — Bounded byte output

Accepted. Semantics 5, native ABI 5 and worker protocol 7. The graph and
query storage layouts are unchanged. Stage versions, code generation,
verification and worker identities include the new behavior.

## Program model

A function declares a sorted subset of `["input","output"]`. A caller must
declare all capabilities of its callees. Pure functions and input readers
continue to behave as [before](0017-input-snapshots.md). An entry with the
output capability begins with a fresh empty byte sequence. Passing the input
and producing output use disjoint regions. A writer never receives access
to a host path, descriptor, stream or arbitrary address.

| Form | Scope | Semantics |
| --- | --- | --- |
| `["emit",e]` | Function body with output | Evaluate the i64 expression once. Append its byte and return the same i64. |
| `["output_length"]` | Writer postconditions and sampled property predicates | Number of bytes produced by this invocation, as i64. |
| `["output_byte",i]` | Same as above | Return the unsigned byte at zero-based i64 offset `i` as i64. An invalid index fails a bounds guard. |

Emitting outside 0 through 255 fails with `byte_range`. Appending beyond
16 MiB fails with `output_limit`. Check the value before capacity. An
execution failure has no successful result or output. A body cannot read
the destination. This makes the sequence produced by a call independent
of the preceding prefix whenever it fits.

Evaluate strict operands once in order, including unused results, array
length operands, both sides of `and` and `or`, and call arguments before
the callee. Records use sorted field order. Only the chosen `if` branch
and active iterations contribute. For example, the following body copies
the input and returns the last byte, or zero when empty.

```json
["fold",16777216,["input_length"],0,["emit",["byte",["local",1]]]]
```

## Interfaces

- The isolated `graphc run` returns JSON with the ordinary result and a
  window on the output. Add `--stdout` to emit only the complete raw
  bytes and send errors and policy denials to stderr. This flag requires
  a writer. Input still requires `--stdin`.
- A standalone writer built with `--exe` sends the bytes to stdout without
  a newline or the typed return value. The typed result remains available
  from the worker or C API. A host write error can leave a partial stream
  after successful evaluation.
- `Runner::execute` and `executeMany` take a final capture pointer.
  A writer requires it. On success a batch returns one independent byte
  string per case. On error the caller's previous capture is untouched.
- `graph.execute` includes `output` or `outputs`. Each window describes the
  full byte count, BLAKE3 digest under the `output-bytes` domain, byte
  offset, `data` and optional `next`. Split a 4 KiB preview budget evenly
  across cases. Use UTF-8 when a window is valid text and a lowercase hex
  object otherwise. Decode each window to **bytes** before joining.
- `graph.output` reads up to 32768 bytes by digest and offset. Only the
  latest execution in this session retains its captures. No new query,
  link or worker is needed. A new execution clears the old set, including
  on a guard failure. Closing the session drops the data. A one-shot CLI
  call cannot page a previous process's output.

## Evidence

Unit and integration tests of writers require an explicit `expected_output`
using the same byte representation as input fixtures. Canonicalize it
before computing the test revision. Compare all bytes as well as the
typed result. On a mismatch report the first offset and differing byte
values, with null for an exhausted string. Samples include a digest of
the ordered output identities. A change to an expectation affects the
test, with no change to the executable program.

Symbolic execution tracks the running length and the intervals contributed
by each live emission or call. Empty or inactive intervals cannot satisfy
a read. Every append checks remaining capacity before adding the interval.
An established callee postcondition constrains its own fresh symbolic
byte array and length. It says nothing about the space in the caller's
buffer. The caller must prove each slice fits after all preceding writes.
If a weak contract allows an overflow that may be infeasible, the result
is abstract and remains unknown. No assumption permits reading unwritten
bytes. Exported SMT-LIB uses QF_AUFBV.

The existing [bounded loop limits](0015-local-values-and-folds.md) apply.
Symbolic output expansion also stops at 4096 segments and charges every
inspected segment to the formula budget. Returned model output is omitted
beyond 4096 bytes or 1024 segments. A missing model output is distinct
from an empty one.

## Native boundary

An emitting implementation receives the destination pointer, its capacity
and a pointer to a shared 64-bit cursor after the depth and optional input
parameters. Only the host entry initializes the cursor. Byte addressing
and stores occur inside the valid control-flow region. A failure at an
emission carries [the expression site](0022-guard-sites.md), with reason
6 for byte range or 7 for output capacity.

Output-only frame symbols start with `output_graphc_fn_`. Transform symbols
start with `io_graphc_fn_`. Generated typed C wrappers take optional input
bytes and size, then `uint8_t *sink, uint64_t capacity, uint64_t *written`,
then ordinary parameters. Callers must supply non-overlapping valid storage
and a writable aligned count. A null sink is valid for capacity zero.
Capacity must not exceed 16 MiB. A smaller host buffer can fail even for
a function verified with the normal capacity. Treat a C buffer as valid
only after successful return. A custom non-returning failure handler may
see bytes written before the guard.

Protocol 7 adds the Boolean request field `writes`. Writers always use
frames. The magic is `47 43 52 07`. On success each row of words for a
writer is followed by an unsigned big-endian 64-bit byte count and exactly
that many bytes. The parent checks every row, total size, canonical typed
results and complete consumption. Guard packets retain protocol 6 layout.
Each case has the full 16 MiB semantic capacity, with an additional 16 MiB
**aggregate** transport limit. Exceeding the latter emits status 255
without a body. This is a non-reusable resource error. The supervisor
does not report a program guard or pass. No result packet is sent until all
cases succeed. [Worker limits](0020-worker-filter.md) remain in effect.

## Tests

[Verification and execution](../../tests/Verification/Output.cpp) cover
conditional emission, relative callee contracts, equivalent rewrites,
counterexamples, semantic versus batch capacity and exact limits.
[End-to-end tests](../../tests/Integration/output.py) exercise draft
edits, failed publication, paging, C and C++ calls, binary streams, native
guards and snapshot import. [Worker protocol tests](../../tests/Unit/ReplyTest.cpp)
reject every truncation of a two-case reply.
