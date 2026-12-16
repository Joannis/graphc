# GraphC validation record

These observations use binaries built from `7cc27b7` on 16 December 2026.
The [demo driver](../examples/demos.py) at `e1ed9b5` adds explicit object
comparisons using the same binaries. The
[benchmark report](../benchmarks/RESULTS.md) identifies its own revisions.
Run the [clean build](../README.md#build-from-a-clean-checkout) first.

## End-to-end acceptance

```sh
ctest --preset dev --output-on-failure
python3 examples/demos.py --bin build/dev
```

The driver creates temporary stores, performs the edits and checks actual
query counters. It fails on unexpected recomputation.

| Demo | Change | Observed result |
| --- | --- | --- |
| A | Compile and verify the six-function application again | 24 compilation and 30 verification cache validations. Zero query executions, solver checks or JIT links. |
| B | Edit Distance | Only Distance compiled. Distance, Navigation and Application tests ran. Motor, Telemetry and Serialization stayed cached. |
| C | Replace `x + 1` with `x - (-1)` | Only increment compiled and needed a new proof. The twice proof remained valid. Both empirical tests ran. |
| D | Change the Motor test alone | Only that test ran. No compilation or proof ran. |
| E | Close the first process and repeat in another | The new process matched every object digest. The two calls reused 54 query results and ran zero queries. |
| F | Edit, break and repair a function through MCP | Two counterexamples, a rejected publication and a rejected test deletion. The corrected draft executed to 42 and committed with zero repeated queries. |

The two calls use separate engines. Some of the 54 hits validate the same
underlying records in both engines. The [CLI smoke test](../tests/Integration/demo.py)
compares a cold, warm and cache-disabled native object byte for byte. All three invocations
returned 42. The warm invocation validated four stage results and linked once.
A subsequent warm verification of its test and contract validated six results
with no JIT work. The release fixture additionally passes a host C link check
using both exported objects. Native execution is confined to the worker.

## Platforms and tools

The machines used upstream LLVM and MLIR 22.1.8. The macOS host was an Apple
M4 Max. Ubuntu x86-64 ran under local emulation. The two Linux ARM64 guests
ran on this same physical Mac. The two GitHub Actions workflows were checked
with `actionlint`. These numbers describe local runs.

| Environment | Build | Compiler | SQLite | Z3 | Passing CTest tests |
| --- | --- | --- | --- | --- | --- |
| macOS 27.0.1 ARM64 | Debug and Release | Apple Clang 21 | 3.54.0 | 4.16.0 | 94 each |
| Ubuntu 24.04.5 x86-64 | Release | GCC 13.3 | 3.45.1 | 4.8.12 | 94 |
| Ubuntu 24.04.5 ARM64 | Release | GCC 13.3 | 3.45.1 | 4.8.12 | 94 |

Fresh Git archives built using the documented presets on macOS and Ubuntu
x86-64. The macOS source path contained spaces. The normal suite includes
installation, relocation and a separate CMake client. It runs the dialect
fixtures under lit on Ubuntu and directly with FileCheck on macOS.
The ASan and UBSan preset passed 93 tests on each of macOS ARM64 and Ubuntu
x86-64. It omits the SDK relocation check. A separate macOS
ThreadSanitizer build passed the 21 query and parallel tests five times.

## Correctness checks

- [Store tests](../tests/Unit/StoreTest.cpp) exercise immutable revisions,
  metadata, history, rollback, snapshot isolation and recursive components.
  The SCC tests compare invalidation with an independent reachability check.
- [Query tests](../tests/Invalidation/QueryTest.cpp) check historical reuse,
  red-green propagation, negative reads, cycles, deferred payloads and corrupt
  rows. [Parallel tests](../tests/Invalidation/Parallel.cpp) exercise concurrent
  readers, changed heads, wait cycles and deep proof dependencies.
- [Competing MCP processes](../tests/Integration/agents_race.py) race to
  publish on one head. [Recovery tests](../tests/Integration/recovery.py)
  kill test servers before and after publication and abort a final root update
  with a SQLite trigger. They check graph bindings, foreign keys, signed export
  contents and recovery of reusable results after reconstructing the draft.
- [Whole-program comparisons](../tests/Invalidation/programs.py) used two
  independent MCP processes on the same committed base. One used four workers
  and persistent caching, the other used one worker with both caches disabled.
  They matched objects and full verification reports on 312 drafts, including
  126 rejected drafts. Reverting to a previously checked program needed no
  new query executions.
- [Arithmetic comparisons](../tests/Verification/differential.py) exercised
  320 generated functions on 256 argument vectors each at O0, O2 and fresh
  O2. All 245,760 native values agreed with a separate Python evaluator.
  Z3 verified 640 fixed-input contracts. These concrete checks do not prove
  the translator correct for every program.

The extended runs used the following seeds from the repository root.

```sh
for seed in 7 11 1337 59131 9221 44641 32160 1281; do
  python3 tests/Invalidation/programs.py build/release/graph-mcp --rounds 32 --seed "$seed"
done
for seed in 0 1 7 11 19 29 153 261 817 1029 1337 4591 8341 15123 42424 51519 61789 99999 1234567 98654213; do
  python3 tests/Verification/differential.py build/release/graphc --seed "$seed"
done
```

## Compatible and incompatible workers

Two [Apple container](https://github.com/apple/container) guests booted
separate Linux kernels with distinct boot IDs and independent filesystems.
Each built the same source archive. The producer's transfer directory contained
only `program.gcs` and the signed content store. The consumer mounted that
directory read-only and used a new SQLite store. It received the worker pin
and digests separately. The [handoff script](../tests/Integration/handoff.py)
also drives the [manual workflow](../.github/workflows/handoff.yml).

Run the producer on machine A with a new transfer directory.

```sh
python3 tests/Integration/handoff.py produce build/release/graphc "$TRANSFER"
```

On machine B, supply the producer's trusted outputs as environment variables.

```sh
python3 tests/Integration/handoff.py consume build/release/graphc "$TRANSFER" \
  --trust "$WORKER" --manifest "$MANIFEST" --archive "$ARCHIVE"
```

The compatible consumer resolved the release policy with **14 reused records
and zero executions**. It exported two native objects, discovered `twice` by
name and executed `twice(40)` to 42 with a single JIT link. Both guests
independently rebuilt the objects with caching disabled and matched the
transferred object-set digest. The same handoff was then imported into two
additional fresh stores with different targets.

| Consumer | Records reused | Queries executed | What survived |
| --- | ---: | ---: | --- |
| Linux ARM64 | 14 | 0 | All compilation, verification and reproduction records |
| Linux x86-64 | 6 | 8 | Two type checks, two MLIR modules and two solver results |
| macOS ARM64 | 4 | 10 | Two type checks and two MLIR modules. The solver version also differed. |

Each architecture-specific object set matched its own cache-disabled build.
These digests identify the release example under the recorded environments.

| Content | BLAKE3 digest |
| --- | --- |
| Semantic snapshot | `2b766e7ccec428d85c2e9598bb1ca94089b1f16ad4fe2675bb1986aa1b52650a` |
| Portable archive | `86a23c19b3bda0f90d21bbc20af4d179c0aaff63a343dbe40566c9bfc0c9f5be` |
| Linux ARM64 objects | `e8effd68c9a368b17e78a271273c944658221038d0001f9026bb2ec4935d9aa6` |
| Linux x86-64 objects | `862fc29b21b7f9fcce831bc8a5e963b5de9e980df67cc1d14236da1813b9e7cd` |
| macOS ARM64 objects | `3f1e7f5131ef662f53086c14911309334edfbb821e00c6aa38e6adc3e4c1be38` |

This checks compatibility and reuse on separate virtual machines sharing a
physical host. Transfer uses files or a mounted directory. A trusted worker
can supply executable code and proof results. See [the trust
model](rfcs/0008-cache-exchange.md) before importing results.

## Across compiler revisions

The [compatibility driver](../tests/Integration/compatibility.py) takes paths
to two trusted GraphC executables. Each needs its own matching `graph-runner`
beside it. The driver signs the release fixture using a temporary key, imports
it in a new process and checks the origin of each of the 14 query records with
`graph.explain`. It also compares the resulting object set with a cache-disabled
build and executes `twice(40)`.

To reproduce the macOS ARM64 revision comparison, run the following in a Git
checkout that contains both revisions.

```sh
work=$(mktemp -d)
for rev in 4fb0678 7cc27b7; do
  mkdir "$work/$rev"
  git archive "$rev" | tar -xf - -C "$work/$rev"
  cmake -S "$work/$rev" -B "$work/$rev/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
  cmake --build "$work/$rev/build" --target graphc --parallel 4
done
python3 tests/Integration/compatibility.py \
  "$work/4fb0678/build/graphc" "$work/7cc27b7/build/graphc" \
  --expect-reused llvm_ir compile
```

In both directions, the changed type checker, MLIR materializer, contract
verifier, tests and reproducibility checks ran for both functions. The new
MLIR matched the old output, so the two LLVM IR results and the two native
objects remained usable. A second release build reused all 14 records. Using
`7cc27b7` on both sides also gave 14 hits on the first import. All three
checks returned 42 and matched the fresh object-set digest. For other pairs,
omit `--expect-reused` to report the observed stage counts.
