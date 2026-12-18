# RFC 0063 — Bounded external transfers and native command recordings

## Decision

Extend the typed external interface from [RFC 0044](0044-external-calls.md)
and the standalone binding from [RFC 0060](0060-native-package-bindings.md).
Use the same capability table for native calls, provider calls, tests and
replay. A database statement, a network buffer or a variable string can
cross a call boundary in one operation without exposing an arena address.
Keep inline-only packages and their existing v1 adapters usable.

## Interface and lifetime

```json
{
  "params": [{"view":"bytes"}, "i64"],
  "result": "string",
  "buffers": {"lifetime":"call", "inputs":[4096,0], "result":8192}
}
```

Include `buffers` exactly when a collection is present. Every position
has a byte bound. Zero identifies an inline value. The sum of input
bounds and the single result bound each have an independent 65,536 byte
ceiling. Empty transfers are legal. Supported storage types are `bytes`,
`string` (strict UTF-8, no terminator, embedded zeros allowed) and
`{"vector":"i64"}` (big-endian two's complement, bounds and lengths
divisible by eight). Other widths, nested collections and mutable views
require a future encoding.

Borrow an immutable view of an owner or input slice. Keep the read
loan through evaluation of all subsequent operands and the call.
Expire it on return. Reject a transferred owner argument or an escaping
borrowed result. The host validates the returned bytes, then imports
a fresh owner charged to the current graph arena. Text indexing still
counts Unicode scalars. Transfer costs and bounds count encoded bytes.
These are memory operations, including calls with only borrowed inputs.
The external capability is a separate requirement.

`["text_literal",s]` and `["bytes_literal",s]` construct an owned
string or the UTF-8 bytes of static text. They share the per-function
1 MiB literal budget with `emit_text`. Each evaluation incurs a new arena
allocation. `try_alloc` can handle failure. Reject unsupported symbolic
proofs. Never infer external correctness from a recording.

## Worker and provider

Worker protocol 12 appends a four-byte unsigned big-endian payload length
after the input and result widths of each external call header. Each
view contributes three words `[byte_count,0,0]`. Concatenate its bytes
in parameter order after all input words. Inline calls have an empty
payload. The broker derives types, lengths, bounds and expected result
from the checked site. Reject invalid padding, invalid encodings,
unconsumed bytes or mismatches before dispatch. A collection response
has one length word followed by exactly that many bytes. The worker
bounds its copy even if the broker fails. No allocator or provider
runs in the post-filter bridge.

Grants match the full interface, including bounds. Buffered providers
use the usual typed JSON transport with request and response limits of
256 KiB. Inline providers retain their 64 KiB limits. Refuse to route a
native package import through a live worker provider.

## Standalone host and trust

Declare `graphc.native/2` and export `graphc_native_2_ID` as
`GCNativeProviderV2` from `graphc/Runtime/NativeBinding.h`. The distinct
symbol prevents calling a v1 adapter with the changed convention.
Version 2 supports inline operations alongside buffered ones. The v1
prefix keeps inline fields and checked resource tokens. Zero out view
descriptors and reserve one zero word for an owned result. The
parameter-indexed `inputs` give a kind, pointer and length per view.
Write into the host-supplied `output.data` and set `output.written`.
The host checks the original region, capacity, kind, reserved word,
length, element alignment and encoding. All transfer pointers expire
when the callback returns. Copy data needed by a retained resource.
Resources still use the per-invocation creator, resource kind, nonce,
generation, release and destructor checks of RFC 0060.

A linked C adapter is trusted native code with the command's OS
permissions. Buffer validation cannot sandbox it or enforce a promise
to discard a pointer. No graph, package or recording grants authority.
Operators still pin the adapter, target, package, allowed libraries,
options and budgets. Launchers explicitly grant each operation. The
CLI, MCP server and verifier never load the adapter.

## Record and replay

Use `graphc.replay/2` whenever any declared interface contains buffers,
even on an untaken branch. Otherwise use `graphc.replay/1`. Record the
complete interface table, case, operation, typed arguments and result.
Match bytes, text and integers exactly, including embedded zeros. Reject
missing, reordered, extra or incompatible calls. Keep the existing 256
call and 256 KiB transcript limits, including JSON expansion.

A standalone native **command** accepts `--record NEW_FILE`. Reserve a
private path exclusively before execution and write the transcript after
success. Clean up the reservation on ordinary errors. A crash or I/O
failure can leave an incomplete file. Services do not offer recording.
Recordings can contain confidential application data and opaque tokens.
Protect them accordingly. Launch option values and adapter paths are
excluded from the recording schema. Replaying a recorded token reproduces
its value without opening a resource. Independent live commands can issue
different tokens. Replay cannot undo external effects or prove the linked
library correct.

## Compatibility and evidence

Use semantics 16, target ABI 10, type query 10, MLIR query 8 and test
query 11. Stamp the worker, decoder, bridge, broker and transfer rules.
A bundle or installed receipt requires semantics 16 only if its functions
use a buffered interface or owned literal. Preserve semantics 15 for
static writers and 14 for earlier graphs. No database migration is
needed. The external signature contributes to capability identity, grant
matching, resolution and all relevant queries. A changed bound or tape
invalidates dependent tests. Replaying a cached pass executes no calls.

See `tests/Integration/buffers.py` for worker, native, replay and
allocation cases, and `CapabilitiesTest.cpp` for malformed packets.
