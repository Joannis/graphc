# RFC 0088 — Standalone browser WebAssembly

## Decision

Use upstream LLVM's WebAssembly backend with the same typed GraphC MLIR
and guard lowering as the native compiler. The target is fixed to
`wasm32-unknown-unknown` with bulk memory and nontrapping conversion.
The `wasm_object` and `wasm_bridge` queries (revision 1) pin the target,
features, LLVM version, optimization, lowering rules and frame ABI.
A body-only edit recompiles the edited function. The caller depends on the
callee interface, and the bridge depends on the entry signature. Every
final link executes `wasm-ld` in a private directory with fixed arguments,
a minimal environment and a time limit. Its count is reported separately.
A build without this linker diagnoses the missing tool.

`graphc.wasm/1` identifies the entry, signature, guard table, frame sizes,
object and bridge digests, graph revisions, adapter digest and SHA-256 of
the linked module. A maximum of 256 functions, 64 MiB of object inputs,
16 MiB per module and 64 MiB linear memory (including a 4 MiB stack)
bounds the interface. MCP inline responses are limited to 512 KiB of
module bytes and 128 KiB of manifest. Use a directory build for larger
outputs. No WASI or other imports are permitted.

## Browser frame

`graphc_run` accepts four-byte offsets to parameter words, result words
and input, a 64-bit input length, a four-byte output offset, a 64-bit
capacity and a four-byte offset to the 64-bit count. Each GraphC value
slot is a little-endian 64-bit word. The bridge adapts both existing
entry conventions. On a checked failure, `graphc_fail` records guard code,
UUID halves and source site in the four volatile words at
`graphc_status` before trapping. Other traps remain engine errors.
A call always starts with a fresh instance, including after failure.

`createGraphC(bytes, manifest)` checks the module checksum and rejects
imports. Its returned function accepts argument values, an optional
Uint8Array and an optional output capacity. Both byte streams have a
16 MiB maximum. Integer inputs outside JavaScript's safe integer range
require BigInt or quoted decimal notation. Results use BigInt for large
integers. The adapter checks bounded strings, scalar ranges, tags, lengths,
record keys, recursive capacities and canonical result words.
`loadGraphC()` resolves the adjacent module and manifest over HTTPS
or localhost. The example page executes in a disposable module worker
with a ten second cutoff. The checksum detects mismatched files. Serving
authentic code, adapter and manifest remains the operator's responsibility.

## Verification boundary

Explicitly reject host ABI calls, dynamic ownership, task groups, service
adapters and CPU-pinned library resolutions. A CPU choice also cannot
authorize device lowering. The browser build checks the ordinary graph,
package and application obligations. A browser-specific review domain
`app-review/wasm/1` prevents applying a native review to a browser build.
A native object reproduction requirement cannot authorize browser
artifacts. Native execution tests remain native evidence. Live tests
execute linked modules in separate Node and Chromium processes, compare
typed outputs with the isolated CPU worker, exercise the served page,
diagnose traps and compare warm and fresh builds.
