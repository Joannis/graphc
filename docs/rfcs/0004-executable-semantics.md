# RFC 0004 — Executable semantics and runtime ABI v1

Accepted for the first native slice. [RFC 0015](0015-local-values-and-folds.md)
adds local bindings, bounded iteration, bit operations and a bounds guard.
[RFC 0043](0043-dynamic-values.md) specifies additional integer widths,
floating-point arithmetic, dynamic sequences and the current frame ABI.

A function has exactly three semantic fields. Its `interface` contains ordered `params`
and a single `result`, using `i64` or `bool`. The effects array must be empty. A local
operation tree forms the `body`. Each call induces an implementation edge to the callee.
The checker derives the set of calls independently and rejects missing or surplus edges.
A name can live in metadata without affecting code. Shared, independently editable
computations use function nodes. Local expression positions have no independent UUIDs.

```json
{
  "interface": {"params": ["i64"], "result": "i64"},
  "effects": [],
  "body": ["if", ["gt", ["arg", 0], 0], ["mul", ["arg", 0], 2], 0]
}
```

| Expression | Semantics |
| --- | --- |
| Signed integer or Boolean literal | Exact signed 64-bit bit pattern or one bit |
| `["arg", n]` | Zero-based argument |
| `add sub mul` | Two i64 operands, result modulo 2^64 |
| `div rem` | Signed division truncated toward zero and corresponding remainder. Both reject zero divisors and INT64_MIN with −1 |
| `eq ne` | Matching types, Boolean result |
| `lt le gt ge` | Signed i64 comparisons |
| `and or not` | Strict Boolean operators |
| `["if", condition, yes, no]` | Evaluate only the chosen branch. Both branches must have the same type |
| `["assert", condition, value]` | Evaluate the value only if the Boolean condition holds, otherwise fail |
| `["call", uuid, ...]` | Exact typed signature, arguments evaluated in order |

Operands otherwise evaluate left to right. There are no implicit conversions, mutable
memory, foreign calls, floating point or undefined arithmetic in this subset. The compiler
rejects more than eight parameters, expression depth over 48 and more than 4096 operations
in one expression. The root has depth zero. Each operator and each leaf counts once.
The index in an argument reference and the target UUID in a call are part of their
operation. Only operand expressions increase depth. At most 256 function activations
may be live along any call path.
A further call fails a depth guard. Recursive functions are allowed to execute. The limit
does not establish general termination.

## Query and compilation boundaries

`type_check` produces a typed tree and direct callee signatures. It reads the local
revision and each callee's kind, ABI and effects. `mlir` materializes verified
`func`, `arith`, `scf` and `sem.guard` operations with UUID name locations.
`llvm_ir` replaces guards with conditional failure calls, converts SCF to CF, then
arithmetic, CF and functions to LLVM dialect, reconciles remaining casts, translates
and verifies LLVM IR. Unsafe divisors are also sanitized before division. The module
source name and function attributes carry the UUID. `compile` returns the relocatable
object as a blob. Each stage has its own persistent identity and output fingerprint.

Target-specific keys include the LLVM and MLIR releases, default native triple,
data layout, generic CPU, empty explicit feature set, PIC relocation, machine-code
optimization level (0 or 2), ABI version and disabled inlining and LTO. There is no
cross-unit optimization. A callee implementation change can reuse a caller object.
The execution worker links the current transitive set of objects, once per invocation.

## Worker and limits

The generated `graphc_fn_<uuidhex>` symbol receives remaining depth before typed
operands. `entry_graphc_fn_<uuidhex>` bridges a fixed eight-i64 C ABI and returns one
i64, using 0 and 1 for Booleans. Linkers must supply the non-returning
`graphc_fail(i64 reason, i64 uuidHigh, i64 uuidLow)` handler. [ABI 4](0022-guard-sites.md)
adds a fourth site argument. Reasons 1, 2 and 3
denote division, assertion and depth failures.

Only the sibling `graph-runner` calls ORC. The parent starts it with an empty environment
and dedicated socket, closes unrelated descriptors, caps request and response sizes and
kills and reaps it on timeout (default five seconds). The worker disables ambient
process symbol lookup, binds the failure handler, drops the inherited working directory
and limits CPU time, stack, file size, core dumps and open descriptors. Linux also sets
no-new-privileges and a 1 GiB address-space limit in non-sanitized builds. ASan reserves
a large virtual address range. macOS monitors physical footprint from the parent every
10 ms during I/O and stops the worker above 512 MiB. Sampling can miss transient peaks.

[Worker transport 5](0020-worker-filter.md) adds a mandatory post-link syscall
filter to the default Linux worker on x86-64 and AArch64.
This boundary contains failures of pure generated programs. It does not isolate a
malicious native object from the OS. Use a trusted compiler installation and local
database. No agent operation accepts raw objects, host paths for the worker or
arbitrary MLIR as executable input. The developer tool `graph-opt` only transforms IR.
The parent still trusts LLVM, MLIR and the checked lowering pipeline. Sanitizers
instrument GraphC itself, excluding generated machine code and system toolchains.

## Worker transport v2

[Structural values](0016-structural-values.md) supersede this transport with version 3.

The parent sends a big-endian four-byte canonical-header length, a canonical
`{version,worker,entry,cases,sizes}` value and the listed objects in order.
The worker checks the protocol and implementation stamp before loading objects.
Both binaries derive the stamp from the LLVM release, instrumentation setting,
protocol and the source of the worker and its semantic and ABI dependencies.
The parent checks the stamp on the response as well. This detects accidental
version skew. It does not authenticate a worker installed by an adversary.

A batch contains 1–256 argument arrays for one pure entry. Validate all signatures
before compiling. The entire batch shares one process, one ORC link and one resource
budget. The worker reports ordered i64 results or stops on the first runtime guard
with the zero-based case index and originating function UUID. A timeout, malformed
reply or worker mismatch is inconclusive. Objects remain limited to 64 MiB total
and 65,536 units, headers to 1 MiB and responses to 4 KiB.

## Differential check

`graph.execute` accepts either a single argument array or a batch in `inputs`.
A batch returns the ordered `results` array. The operation has no authority to
write verification evidence. When a batch stops on a guard, the diagnostic
includes the failing case number and no partial successes.

The [differential test](../../tests/Verification/differential.py) generates typed
eight-argument trees, checks boundary and seeded inputs against a separate Python
integer implementation and repeats the check at both optimization levels and
with reuse disabled. It asks Z3 to check concrete input points independently.
Run another corpus with `python3 tests/Verification/differential.py build/dev/graphc --seed 7`.
Finite testing does not establish equivalence for all inputs or functions.
