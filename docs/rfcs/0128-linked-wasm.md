# RFC 0128 — Validate the linked WebAssembly entry and memory frame

## Boundary

The new `wasm` stage of `graph.validate_translation` (revision 4)
compares the typed program with the actual linked WebAssembly entry.
The target is wasm32-unknown-unknown. A CPU triple is inapplicable.
Use the pure inline domain, optional candidate and typed precondition of
[RFC 0093](0093-translation.md). Compare every output lane, termination
versus guard failure and the first guard reason. The environment is a
fresh instance using the frame layout in [RFC 0088](0088-browser.md).
The module itself includes the generated bridge and failure callback.
A proof does not cover the JavaScript adapter, browser engine, JIT,
hardware, elapsed time or diagnostic site and node labels.

## Tracked link

`wasm_link` revision 1 reuses the ordinary linker invocation, with
all closure traversal, bridge and object reads tracked. The environment
identifies the configured linker file. The result is a content-addressed
binary blob. The normal publication path still links explicitly and
checks the bytes it is about to deliver. Changes to a callee can
invalidate the link even when the caller's object is reusable. The
verification report includes the linked blob digest, bridge and module
object digests. The additional `validation_links` statistic counts
completed validation links only. It is absent on a cache hit.
A build's `link_executions` counts its explicit links separately.

## Validation

Read the closed stripped module with bounded LEB decoding, including the
padding permitted for fixed-size relocation fields. Check all section
lengths, signatures, function bodies, local indices, branch continuations,
operand types, memory and exports. Require the exact three globals,
one memory and four exports of the browser ABI. Reject imports, startup
code, tables, data segments, extra sections and unmodeled instructions.
Only the compiler's tracked artifacts reach this decoder.

Symbolically evaluate structured branches, loops, direct calls, scalar
memory accesses, copies, fills, bit operations, arithmetic and conversions.
Model a fresh zero-filled memory with little-endian lanes at the exported
heap base. Require fixed addresses, protected inputs, bounded accesses,
a restored stack pointer and no stream output on success. A terminating
unreachable instruction must have a valid reason in the exported status
word. Preserve trapping versus saturating numeric conversions, signed
zero and the uncertainty of NaN encodings. Possible faults and exhausted
loop expansions must be excluded on the input domain.

Limits include 16 MiB per binary, 1,024 functions and types, 131,072
decoded instructions, 2,048 locals and stack values per function, 256
nested control blocks, 65,536 visits, 4,096 branch splits, 96 pending
paths, 2 MiB of transfer work and 65,536 modeled bytes per path. Use
the 64-backedge proof limit per destination and frame. Reject or report
an unresolved analysis outside these bounds.

## Release policy

Require `stage:"wasm"` in an operator's `graphc.policy/2` translation
rule for the entry. A verified publication compares fresh bytes with the
validated image. For [tensor bundles](0125-browser-tensors.md) each
embedded kernel needs its own review. The byte ranges are recorded
while packing, then rehashed from the final output. The tensor schedule
and host remain separate assumptions. Reproduction evidence for native
objects cannot substitute for this check. A WebAssembly review alone
cannot authorize a CPU executable or a WebGPU shader.

The [mutation suite](../../tests/Verification/WasmTranslation.cpp)
substitutes erroneous linked bytes without executing them. The
[agent suite](../../tests/Integration/wasm_validation.py) exercises
a changed child, a stale policy, negative witnesses, warm and fresh
checks, both optimization levels, two tensor kernels and a locked
application through the same gate.
