# 0028 — Cross-compilation and target evidence

GraphC can generate relocatable code for all five baseline targets from
one process. The supported Linux triples are `x86_64-pc-linux-gnu` and
`aarch64-unknown-linux-gnu`. Apple Silicon uses `arm64-apple-macosx14.0.0`
with an explicit minimum deployment version. iOS devices use
`arm64-apple-ios17.0.0` and the simulator on Apple Silicon uses
`arm64-apple-ios17.0.0-simulator`. All five are little-endian
with 64-bit pointers. The LLVM installation must include X86 and AArch64.
The allowed list keeps unchecked platform, feature and data layout strings
out of LLVM.

## Selection

`graphc version` reports the host `target` and supported `targets`.
Select the exact triple on `graphc build`, `graphc verify` and
`graphc cache export` with `--target TRIPLE`. Omit it for native code.
The C++ API exposes `Target::forTriple(triple, optimization)` and
`Target::native(optimization)`. Both choose the generic CPU, no extra
features, position-independent code, and either default GraphC code
generation (0) or optimized code generation (2). The layout comes from
the corresponding LLVM target machine. Code generation checks the
module's triple and layout against the machine.

The CLI and MCP `graph.compile` and `graph.explain` operations take an
optional `triple`. Selection applies to one call and leaves later queries,
execution and commit checks on the session target. The `target` identifier
in a scoped verification report remains a logical node UUID. A CLI
verification report uses a separate `triple` to identify the platform.

## Dependencies

Type checking, semantic MLIR and the mathematical meaning of contracts
are shared across these targets. LLVM IR records the selected triple and
layout. LLVM IR, objects, object catalogs and reproduction checks use
the full compilation identity, including target, options, ABI version
and LLVM release. The graph snapshot and public export digest remain
unchanged. The object manifest and aggregate object digest identify the
chosen target. There is no cross-platform link step in the compiler.

A test query includes the compilation and worker identities. An exact
matching trusted observation may be reused. Otherwise a foreign-target
test reports non-reusable `unsupported` and a target diagnostic. It counts
as a query attempt, with zero test executions and zero worker links.
Policy checks still require every declared obligation. In particular,
a passing host test cannot satisfy a test for a new target. For a graph
with no tests, a policy requiring contracts and object reproduction can
be evaluated for a foreign target entirely on the build machine.

`run` and `build --exe` require the native target. The C++ worker and
linker adapters check the object format and machine fields before
dispatch. Mach-O checks include the platform in the build version, since
macOS, iOS and the simulator share a format and architecture. This is a
compatibility check. It cannot authenticate an object
or authorize a worker to supply executable code.

The iOS triples only produce objects and static libraries. No GraphC worker
runs on iOS, so a test for either triple always reports `unsupported`.
A simulator run by the host application is not GraphC evidence. Executables
and services fail with `target`, and an adapter contract naming an iOS
triple fails with `native_contract`. Translation validation uses the same
AArch64 Mach-O model as macOS.

## Deployment

For a host application, produce `--out NEW_DIR` or a
[static library](0037-static-libraries.md) and use the matching
platform C toolchain to compile against `graphc.h` and link the objects
with `graphc_guards.c` or a compatible failure handler. No target C SDK is
needed to produce the relocatables. The recipient needs a compatible SDK
to link a command. An object set contains native instructions. Only accept
code from trusted producers.

For a signed cache handoff, pin the same committed snapshot on
`snapshot export`, `build --target TRIPLE`, and
`cache export --target TRIPLE`. Supply the same optimization options.
The build machine can sign its compiled units without asserting it
executed foreign tests. In a separate store on the target, import the
signed cache with a trusted worker pin, then import the snapshot with the
selected local policy. The consumer validates the closure, runs missing
tests and compares fresh objects when reproduction is required. The
[rules for trust and revocation](0008-cache-exchange.md) apply unchanged.

The [cross-worker test](../../tests/Integration/cross.py) implements both
roles for the protected release example. It exchanges a graph archive
and a signed cache. Transfer the worker, manifest, archive and aggregate
artifact pins separately through a trusted channel. The consumer checks
each reused object's origin, compares the full object directory to an
independent cache-disabled build, compares both static library packages,
links a C caller and invokes the isolated
ORC worker. The [manual workflow](../../.github/workflows/handoff.yml)
also exercises a separate same-platform handoff.
