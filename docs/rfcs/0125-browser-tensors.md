# RFC 0125 — Portable tensor bundles for WebAssembly and WebGPU

## Selection and evidence

For a committed [tensor program](0124-tensor-programs.md), `graph.compile`
accepts `emit` set to `wasm` or `webgpu` with `shapes` for symbolic axes.
`graphc build DB --root UUID --shapes JSON --webgpu NEW_DIR` emits the
same bytes as MCP. Use `--wasm` for a WebAssembly-only build. Run the
launch policy before linking and follow all tensor kernel interface edges
when checking resolution admissibility. Reject native-only translation or
reproduction policies on either browser target. A GPU request requires
all scalar kernels to support WebGPU.

`graphc run DB --root UUID --device cpu --if-plan DIGEST -- ARG ...`
uses the same pinned native tensor executor as `graph.execute`. Arguments
are separate JSON objects with shape and values. Device and plan flags are
optional. Execution rejects unrelated I/O, replay and provider settings.
A browser bundle has its own identity independent of native resolution.

## Format

A `graphc.tensor-browser/1` directory contains the existing page,
JavaScript module and worker, a JSON manifest and `kernels.bin`. The latter
contains ASCII GCT followed by byte 1, a four-byte big-endian unsigned
length, that many bytes of UTF-8 JSON, then a sequence of complete linked
WebAssembly modules. Limit the descriptor to 4 MiB and the entire binary
to 16 MiB. The descriptor contains the entry, target, concrete checked
layout and one standard scalar module manifest per distinct kernel in
UUID order. Each submanifest carries its byte count and checksum. WebGPU
kernels also carry their shader and checksum. The top-level manifest
records the tensor signature, object pins, SHA-256 of the entire binary,
adapter, page and worker identities. The content address binds this
manifest before insertion of the `bundle` field. Select or distribute a
trusted manifest along with the adapter. A checksum alone cannot
authenticate an untrusted source.

The link count is the actual number of unique kernels linked on the
request. The existing per-function WebAssembly objects, bridge, layout
and optional WGSL queries participate in incremental compilation. No
browser run is cached. Existing single-module builds retain their original
formats, 256-row public GPU limit and `app.wasm` filename.

## Execution

Use `loadGraphCTensor(base)` or `createGraphCTensor(bytes, manifest)`
from `graphc.mjs`. Before execution, check pack lengths, digest and target,
every submodule, scalar signatures, shape and stride bounds, topological
order, contraction order, counts and work limits. The program materializes
all inputs before its first asynchronous wait. It supports the same
deterministic reductions and layouts as the native host. In WebGPU mode
the private scalar path allows up to 8192 lanes per dispatch. Compare
every result word with the linked WebAssembly function on the identical
canonical inputs and reject disagreements. Host remapping and scheduling
remain trusted. The supplied page confines the computation to a worker
with a ten-second outer timeout. Embedders should likewise use a worker
with an application deadline.

[Browser tests](../../tests/Integration/tensor_browser.py) cover CLI and
MCP byte identity, warm and uncached builds, WebAssembly-only execution,
64-bit boundary values, malformed descriptors with recomputed checksums,
odd reductions over multiple grids, a live WebGPU comparison and the
interactive page worker. These comparisons apply to the observed inputs.
