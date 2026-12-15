# RFC 0001 — Out-of-tree toolchain

Accepted for bootstrap.

Use the CMake packages for upstream LLVM and MLIR 22.1.8. Both supported platform
distributions supply shared libraries. Linking one copy of LLVM avoids duplicate option
and target registrations. The LLVM Support library provides BLAKE3 and JSON for wire I/O.
SQLite provides local transactions. No service is needed to configure an offline build
with all dependencies installed.

Pin exact versions because the MLIR APIs, pass pipelines and emitted code may change even
when graph semantics do not. Include lowering and toolchain identities in artifact queries.
Never serialize MLIR objects or depend on the ordering of an LLVM hash map for identity.

Use GoogleTest for library invariants, CTest for discovery and Python standard library
drivers for process boundaries. Use FileCheck for textual compiler diagnostics where useful.
