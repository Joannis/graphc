# RFC 0104 — Checked WebGPU batches with a WebAssembly reference

## Decision

Use `graph.compile` with `emit: "webgpu"`, `graphc build DB --root UUID
--webgpu NEW_DIR` or `graph.app_preview` and `graph.app_build` with
`webgpu: true`. The latter also supports `graphc build --locked --webgpu`.
Use the same [MLIR GPU](0087-gpu-kernels.md) and [WebAssembly](0088-browser.md)
queries on one snapshot. Both targets must accept the program. A pinned
CPU choice, native grant, object reproduction or CPU translation
requirement cannot authorize publication for this target.

## Identity and review

`graphc.webgpu/1` extends the reference frame manifest with the
[product layout](0101-gpu-products.md), WGSL source in `shader`, query
output in `kernel`, `shader_sha256`, worker and page digests. The original
`sha256` and `bytes` describe the WebAssembly module. `bundle` is the
digest of this canonical manifest before adding the `bundle` field, in
the domain `browser-gpu/1`. Build reports use the bundle as the artifact.
A client must authenticate the complete release separately. A checksum
can only detect disagreement with the supplied manifest.

Checked application preview links in a disposable directory. It reports
the kernel, artifact and one link execution. Combine the application
review in domain `app-review/webgpu/1` with that exact bundle in domain
`app-review/browser-gpu-bundle/1`. Recompute before publication. A review
for another target or a different shader, module or host is inapplicable.
An ordinary Wasm application keeps its existing manifest and review format.

## Execution

Serve the output directory over HTTPS or localhost. Await
`loadGraphCGPU()` from `graphc.mjs`, or use
`createGraphCGPU(bytes, manifest)` with the adapter returned by the
compiler. Await the returned function on 1–256 argument arrays. Each
launch uses a fresh device and storage buffers and releases them on all
completion paths. The included page dispatches this work in a disposable
Web Worker with the usual deadline.

Check both file digests and validate the shape, exact parameter types
and word strides. Take one canonical copy of the arguments for both
executions. Compute each row using an isolated WebAssembly instance,
then dispatch one thread per row rounded up to groups of 64. Read all
result words. Canonicalize floating negative zero and require agreement
at every word, including for integers. A bad input, guard, unavailable
device, failed launch, validation error or discrepancy rejects the batch
without returning partial results. A successful response gives the
typed results and an accelerator observation with the kernel digest,
thread count, reference and number of words compared.

This is per-input agreement between backends. It cannot prove numerical
accuracy or equivalence on other inputs. GraphC trusts the configured
linker, browser, device software, served code and manifest. There is no
clock or resource guarantee. Raw WGSL is still available for custom hosts
that enforce their own comparisons.

[Integration tests](../../tests/Integration/webgpu.py) cover mismatched
kernels, parameter layouts, bounded batches, signed and unsigned limits,
floating records, use from a worker, locked application builds, target
review separation, edits and cache-disabled builds.
