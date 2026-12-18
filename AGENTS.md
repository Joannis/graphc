# Working on GraphC

- Use upstream LLVM and MLIR 22.1.8 through their CMake packages. Keep the project standalone.
- Configure with `cmake --preset dev`, build with `cmake --build --preset dev` and test
  with `ctest --preset dev`. Use the sanitize preset for decoder and runtime changes.
- Use C++20, RAII and LLVM clang-format. Validate input with recoverable diagnostics.
- Preserve the boundary between the semantic graph, compiler IR and execution worker.
  Never run generated native code inside the CLI, MCP server or test driver.
- Read [the invariants](docs/invariants.md). Add regression coverage for every invalidation
  fix and compare a warm run with fresh execution. Never report cache hits as executed work.
- Record changes to semantics, trust assumptions, wire formats, query keys or storage
  schema in docs/rfcs. Update format and query versions when compatibility changes.
- Keep generated files, build directories, SQLite stores and private keys out of Git.
  Do not publish packages or change repository visibility.

## Native resources

- Declare create, borrow and release in the native contract. Pin state transitions
  and shared or pooled ownership with `graphc.resource/1`.
- Scope each owner and each explicit retain with `using`. Use `lease` for pooled
  connections and discard on uncertain health, incomplete reset or pending work.
  Never persist a handle, project its fields or treat an alias as a new owner.
- Check every exit, including early failure. Test stale aliases, invalid states,
  rejected builds and worker failure. Exercise live adapters in standalone children.
  Replay does not establish that a descriptor was closed or reset.
- Follow docs/rfcs/0068-resource-lifetimes.md for protocol and trust boundaries.

## Checked applications

- For `graphc.app/2`, inspect `graph.app_obligations` while editing. Run
  `graph.app_test` and the locked build before relying on a policy.
- Check every Result and fallible status, or propagate it. Use
  `ignore_result` only with a specific reason. Join tasks before reusing
  a borrowed ticket. Resolve transactions before irreversible effects.
- Preserve operation pins, units and classifications. Keep limits explicit.
  Exercise each protocol outcome, retries, cancellation and timeout. Treat
  sanitizer, reset, cancellation and retry guarantees as adapter assumptions
  until independently established. See docs/rfcs/0072-application-obligations.md.
