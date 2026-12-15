# GraphC

GraphC is an out-of-tree C++20 compiler infrastructure for persistent, typed semantic graphs.
Agents edit logical nodes in transactions. LLVM and MLIR handle compilation. A local
SQLite store holds immutable program revisions and the evidence behind reusable work.

## Build from a clean checkout

Use CMake 3.25+, Ninja, Python 3.10+ for tests, SQLite 3.37+ and the **22.1.8**
LLVM and MLIR development packages with shared LLVM and MLIR libraries. The build uses
LLVM's BLAKE3 implementation. CMake prefers a system GoogleTest 1.14+ and otherwise
downloads a SHA-256 pinned GoogleTest 1.17.0 archive at configure time. Install
GoogleTest first for an offline build.

On an Apple Silicon Mac with Xcode command line tools and Homebrew, install
[llvm@22](https://formulae.brew.sh/formula/llvm@22) and the other dependencies.

```sh
brew install cmake ninja llvm@22 googletest z3
```

On Ubuntu 24.04 x86-64, the following script adds the signed
[LLVM Noble repository](https://apt.llvm.org/) and installs the development packages.
Read the script before using it on a shared machine.

```sh
sudo bash cmake/install-noble.sh
```

Build and run the test suite from the repository root.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
build/dev/graphc version
```

The `release` and `sanitize` presets enable optimized and ASan/UBSan builds respectively.
Use `-DCMAKE_PREFIX_PATH=/prefix` at configure time for a custom installation.

## Status

The graph library supports immutable, content-addressed revisions, typed edges,
snapshots, branch transactions and cycle-aware fingerprints. The query library caches
tracked reads and output fingerprints across restarts. The linked toolchain and
structured CLI have smoke tests. See [architecture](docs/architecture.md), [invariants](docs/invariants.md)
and [development instructions](AGENTS.md).
