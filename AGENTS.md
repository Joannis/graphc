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
