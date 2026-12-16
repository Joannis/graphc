# RFC 0017 — A read-only input effect

Semantics 4 adds one explicit capability. A function with
`"effects":["input"]` receives an immutable snapshot of up to 16 MiB. All its
input-reading callees see the same bytes. Functions with `"effects":[]`
remain pure and may only call pure functions. The checker rejects undeclared
access, duplicate names and unknown effects. A declaration means access
is permitted. A function can use less than its declared capability.

| Expression | Result |
| --- | --- |
| `["input_length"]` | Length in bytes as i64 |
| `["byte",i]` | Zero-extended byte at the zero-based i64 index or a `bounds` guard failure |

No path, stream cursor, syscall, graph-provided pointer or simultaneous
writer participates in evaluation. The data source is a host decision.
The graph cannot mutate or retain this region. A bounded `fold` over the
length suffices to visit the data. [Adler-32](../../examples/adler32.json)
computes a checksum using a record accumulator and no mutable state.

## Boundaries

| Caller | How to supply bytes |
| --- | --- |
| MCP or structured API | Add `input` to `graph.execute` or `graph.add_test`. Use a UTF-8 string or an object such as `{"hex":"ff00"}`. One batch shares one snapshot. |
| CLI | Use `graphc run DB --stdin` and pipe data to the command. Ordinary arguments follow `--` as before. |
| Standalone command | An input-enabled entry reads stdin to EOF. Use redirection or a pipe. |
| C or C++ host | The typed call takes `const uint8_t *data, uint64_t size` before ordinary arguments. The caller must guarantee a stable readable buffer for the duration of the call. A null pointer is valid for size zero. |
| GraphC C++ API | Pass an `Input` snapshot to the runner or test builder. Use `Signature::fromPayload` to read both interface and effects. |

An empty snapshot grants the capability. Omitting it does not. Reject missing
or unexpected input before execution. The standard 1 MiB wire limit and GCV1
record limits apply independently. Larger binary data fits the CLI stdin
path and [session uploads](0029-session-input.md). Buffer the entire
input once. Incremental streaming is outside this ABI.

Test fixtures are part of the test revision. The test builder canonicalizes
valid UTF-8 as a string and other bytes as lowercase hex. The API reports a
separate byte count and BLAKE3 digest under the `input-bytes` domain. Changing
a fixture changes the test identity without changing the subject's code.
The seeded generator varies ordinary arguments and holds the fixture fixed.
[RFC 0030](0030-fixtures.md) adds an alternative UUID and digest reference
for large or shared fixtures.
Property predicates read the same snapshot used for native execution.

## Lowering and cache safety

The type checker records the effects and ABI of each direct call. Both the
typed tree and function ABI projection include effects. A changed declaration
requires specification access, invalidates the target ABI and rechecks direct
callers. A changed input snapshot never specializes an object. Compilation
queries read only graph behavior, signature, effects and target settings.

ABI 3 adds `input_graphc_fn_<uuidhex>` using the [frame ABI](0016-structural-values.md)
followed by the read-only region and its length. Input-reading internal
functions receive the region immediately after the depth budget. An unsigned
comparison rejects negative and out-of-range indices. Only the valid branch
forms the byte address and loads i8. The failure branch reports the subject
UUID and supplies zero if a faulty host failure handler returns.

Worker protocol 4, retained for requests by [protocol 5](0020-worker-filter.md),
supplies either a null data length for a pure call or a
size and that many raw bytes before the object bodies. The supervisor and
worker enforce the independent data and object limits. The worker constructs
the pointer from its own buffer, selects the corresponding typed entry and
reuses that buffer across the batch. No user-supplied native address crosses
the protocol. The usual worker timeout includes transfer and linking.

## Proof scope

The solver uses QF_AUFBV for functions with input. Quantifier-free constraints
use a symbolic unsigned length in range and one shared array from 64-bit
indices to 8-bit values. Each read has a path-sensitive bounds obligation.
Preconditions, body, postconditions and abstract callee specifications all see
the same array. The scalar and structured value domains retain their existing
semantics. The unroller handles at most 64 iterations. The
[loop invariant](0026-loop-invariants.md) for Adler-32 establishes that both
fields stay in `[0,65521)`. It proves byte access safety and bounds for the
packed result at all supported lengths. [Integration tests](../../tests/Integration/input_bytes.py)
separately check checksum values against zlib.

For a concrete counterexample, minimize length before ordinary arguments.
With that prefix fixed, minimize bytes in index order for lengths up to 256.
Witnesses over this limit and incomplete minimizations are non-reusable.
Include an input that can be passed directly to `graph.execute` for lengths
up to 4,096. Above that bound report the length and `input_omitted: true`.
Abstract witnesses involving calls remain inconclusive. Solver limits, the
input domain and both logic names are part of the verifier environment.
