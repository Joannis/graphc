# GraphC validation record

## Language, execution targets and verification

The [guide](language-and-verification.md) maps each feature to the agent
operation, supported domain and executable test. Configure with LLVM and
MLIR 22.1.8. Put `wasm-ld` on PATH before configuration for browser tests.
Use these commands for the full suites and the additional device checks.

```sh
cmake --preset dev
cmake --build --preset dev -j1
ctest --preset dev -j1 --output-on-failure
cmake --preset sanitize
cmake --build --preset sanitize -j1
UBSAN_OPTIONS=halt_on_error=1 ctest --preset sanitize -j1 --output-on-failure
python3 tests/Integration/wasm.py --bin build/dev --require-browser
python3 tests/Integration/gpu.py --bin build/dev --require-gpu
python3 tests/Integration/webgpu.py --bin build/dev --require-gpu
python3 tests/Integration/tensor.py --bin build/dev --require-gpu
python3 tests/Integration/device_validation.py --bin build/dev --browser --require-gpu
python3 tests/Integration/tensor_browser.py --bin build/dev --require-gpu
python3 tests/Integration/training.py --bin build/dev --require-gpu
```

The explicit flags make missing browser or device support a failure. On an
Apple M4 Max with Chrome, the installed release executables produced these
observations.

- The [GPU test](../tests/Integration/gpu.py) compared 253 branching rows
  and 137 reverse-mode gradient rows on both Metal and WebGPU with CPU
  results. Metal also transferred 256 rows at the maximum product width.
  [Checked WebGPU](../tests/Integration/webgpu.py) compared 195 words
  across 65 product rows, ran a Worker batch and rejected an altered shader.
- [Training](../tests/Integration/training.py) preserved weights across a
  learning-rate change. The final weights were `[2,1]` with zero loss on
  both examples. Four f32 device steps agreed with the f64 WebAssembly
  and native runs on these exact inputs.
- The [completion example](../examples/completion.py) found the early
  acknowledgment and duplicate-delivery errors, checked an updated
  implementation against the launch policy and preserved the live mask.
  A browser replay of `[1,1,2,1]` produced masks `[1,1,3,3]`.
- The [independent checker](../tests/Integration/tree_proofs.py) accepted
  33,471 rules for a seven-node integer tree swap. Tampered proofs and
  mismatched pins must fail. A separate [circuit test](../tests/Verification/Certificates.cpp)
  checked the legal domain against all 4,096 encodings of a small Boolean tree.

The `sdk.certificates` test installs only the checking component and moves
its prefix. It rebuilds the checker through the installed CMake package
with MLIR discovery disabled. Both binaries must accept the proof after
the producer store has been removed and reject an incorrect expected pin.

Check reuse separately from execution. The examples repeat verification
or execution with caching disabled. The [policy test](../tests/Integration/analysis_policy.py)
also changes reviewed dependencies and exercises rejected drafts and
reloads. See [the invariants](invariants.md#verification-scope) for the
scope of these checks.

### Compare verification across local builds

The [interoperability test](../tests/Integration/verification_interop.py)
uses at least two builds of the same revision and target. After building
`dev` and `sanitize`, include a release build as follows.

```sh
cmake --preset release
cmake --build --preset release -j1
ctest --preset release -j1 --output-on-failure
python3 tests/Integration/verification_interop.py --bin build/dev build/sanitize build/release
```

On this host all three configurations returned the same seven rule
identities, evidence digests and verdicts for the completion tracker.
The warm runs each reused 48 queries with zero executions or solver
checks. With the cache disabled each ran 638 queries and 13 solver
checks. These counts describe the example and may change with the
implementation.

Each configuration also produced its own certificate. After removal
of the source stores the three checkers agreed on all nine producer
and consumer combinations. All 18 wrong-pin and missing-rule checks
failed as expected. The test compares artifacts and statuses and
checks the zero-work and zero-reuse conditions separately.

## Checked calls and native providers

To check failure handling, wrapper dependencies and the application
analysis budget in isolation, run these tests from the project root.

```sh
checks='^(Catalog\.(NativeWrappers|FailureAnnotation)|NativePackage\.|ObligationSummary\.)'
checks=$checks'|^acceptance\.(runtime_errors|native_imports|wrappers|native_bindings|checked_composition|resource_lifetimes|obligations|transport|telemetry)$'
checks=$checks'|^api\.(checked_errors|flow|tasks|conformance|values)$'
ctest --preset dev -j1 -R "$checks"
UBSAN_OPTIONS=halt_on_error=1 ctest --preset sanitize -j1 -R "$checks"
```

For the full runs, omit `-R "$checks"`. Use matching builds of `graphc`,
`graph-mcp` and `graph-runner`. The builds used LLVM and MLIR 22.1.8 on
ARM64 macOS and in an isolated ARM64 Ubuntu 24.04 container with one
CPU and 5 GiB of memory. Each CTest invocation ran one case at a time.
The tests above cover 32 cases in each preset.

| Host | C++ compiler | Preset | CTest passed | Focused cases passed |
| --- | --- | --- | ---: | ---: |
| macOS 27.0.1 | Apple Clang 21 | dev | 592/592 | 32/32 |
| macOS 27.0.1 | Apple Clang 21 | release | 592/592 | 32/32 |
| macOS 27.0.1 | Apple Clang 21 | sanitize | 590/590 | 32/32 |
| Ubuntu 24.04.5 | Clang 22.1.8 | dev | 595/595 | 32/32 |
| Ubuntu 24.04.5 | Clang 22.1.8 | sanitize | 593/593 | 32/32 |

We compared the passing cases with each build's `ctest -N` inventory.
Each total includes the focused cases. Ubuntu adds three syscall-filter
tests and runs the seven dialect fixtures through lit. macOS runs those
fixtures through [FileCheck](../tests/Dialect/check.py) directly.
Sanitizer builds enable ASan and UBSan and omit `sdk.install` and
`sdk.certificates`. A CTest pass can include both executed and
reused queries.

The standard library installation fixtures use two parallel jobs. With
four jobs on one CPU, the three-second proof deadline sometimes expired
while verifying `std.math@3.0.0` minimum index. GraphC rejected the
installation. The tests retain the solver limits and verification policy.
On a constrained host, pass `--jobs 1` or `--jobs 2` to `graphc init`.
Its default remains four jobs.

During a loaded macOS sanitizer run the [service](../examples/service_load.py)
returned all 1,000 correct echoes but logged two worker step timeouts.
The test rejected the run. Three isolated repeats and the subsequent full
run each verified 1,000 simultaneous connections with zero timeouts and
overloads. The one-second step deadline and 60-second connection limit
were unchanged.

The [failure tests](../tests/Integration/checked_errors.py) require a
check on each distinct call, including nested Results, loop backedges
and cleanup. The [structured value tests](../tests/Integration/structures.py)
reject a record containing an unchecked Result and compare its replacement
across the worker, standalone executable and C and C++ interfaces. The
[wrapper tests](../tests/Integration/wrappers.py) reject unchecked
provider replies. The [native import tests](../tests/Integration/native_imports.py)
alter both declarations and object files. Rechecking an unchanged
GraphC function cannot authorize a different native object.

The Ubuntu sanitizer run exposed two compiler-generated imports in
the companion adapters. GCC 13.3 emitted `__poll_chk` for the TCP
provider's declared `poll` call and `__asan_poison_stack_memory` in
SQLite's `open_granted`. We inspected the undefined symbols of all nine
providers, compiled with and without instrumentation. The regression
test forces both spellings in isolated objects. It requires the source
API declaration for the fortified alias and limits the implicit stack
helper to sanitized ELF builds. Adding a suffix to either must fail.

The [project restoration test](../tests/Integration/project.py) installed
all 11 standard packages on the 3.0 line from a 44-release catalog.
It also recovered earlier catalogs with 33, 27, 26 and 24 releases
from their lock files. [RFC 0144](rfcs/0144-checked-standard-library.md)
describes the compatibility boundary.

The [catalog test](../tests/Integration/standard_library.py) compares
release digests, the index and each verification report across a
cache-enabled build and a serial cache-disabled build. The latter must
execute tests and compilations for both the release and its dependencies.
On an Apple M4 Max the isolated sanitizer command
`graphc stdlib build DIR --no-cache` initially took 384 seconds,
exceeding the old 300-second timeout. The 480-second limit applies to
this subprocess only. With the final binaries, the standalone command
took 251 seconds on macOS and 198 seconds on Ubuntu. These are elapsed
times from individual runs under different loads.

Run `ctest --preset sanitize -j1 -R '^acceptance\.standard_library'`
to exercise both cases. `acceptance.standard_library_catalog` compares
the catalogs. `acceptance.standard_library` builds an independent
catalog, installs the 2.x packages and exercises the public CLI. Each
case has a 600-second limit. Running the script without `--phase`
exercises both paths in the same temporary directory. The separate
[checked library test](../tests/Integration/stdlib_errors.py) exercises
the 3.0 packages, including live file and clock calls and offline replay.

| Cache-disabled verification | Reports | Queries executed | Compilations | Tests | Solver checks on macOS | Solver checks on Ubuntu | Replayed calls |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Releases | 44 | 25,636 | 4,999 | 3,069 | 772 | 780 | 31 |
| Dependency graphs | 24 | 10,215 | 1,807 | 1,581 | 464 | 470 | 0 |

All 68 reports had zero query reuse and zero live calls. The two hosts
agreed on all 44 release digests and the contents of every verification
report after removing counters. With caching disabled the `std.math@2.4.0`
maximum-index proof recurs in seven reports, including the dependency
checks for `std.collections`, `std.time` and `std.testing`. Each of those
seven reports needed two additional solver checks on Ubuntu.

All five builds reproduced the [extended JSON Lines](#streaming-json-lines)
and [record grouping](#memory-and-scalable-collections) reports below.
The 100 MiB stream produced 7,844,608 bytes across 512 groups. The
1,048,576-row record test used exactly its 25,165,920-byte arena. The
reports agreed on allocation counts, peak memory and output sizes.
The stream test upgraded `std.encoding` from 2.0.0 to 2.2.0. The
cache-disabled review reproduced the same 13 equivalence proofs.
Applying the reviewed update used no further equivalence solver checks.
Both the warm and cache-disabled runs linked and executed the program.
Only the cache-disabled run of this pair repeated compilation.

### Solver portability

The [indexed proof and translation tests](rfcs/0150-solver-portability.md)
exercise the same contracts on ARM64 macOS with Z3 4.16.0 and ARM64
Ubuntu 24.04 with Z3 4.8.12.

```sh
cases='^(MemoryProof\.ConditionalIndex.*|Translation\.PreservesEnclosingOperations.*'
cases=$cases'|SemanticLibrary\.GenericReview.*|runner\.protocol'
cases=$cases'|api\.(backend|backend_matrix|gpu|pgo|wasm_validation))$'
ctest --preset dev -j1 --output-on-failure -R "$cases"
UBSAN_OPTIONS=halt_on_error=1 ctest --preset sanitize -j1 --output-on-failure -R "$cases"
```

In a separate MCP check, each of the 13 distinct invariant contracts
in `std.math` and `std.collections` was verified in a draft, verified
again and reconstructed with the cache disabled. All three verdicts
and details matched for each contract. The warm repeats reused 26
queries, with no solver calls. The initial and cache-disabled passes
each made 30 solver checks on macOS and 32 on Ubuntu. The two extra
checks on Ubuntu established both cases of the witness selection in
`std.math@2.4.0` maximum index. No contract or solver limit changed.

The [object matrix](../tests/Integration/backend_matrix.py) checks 178
functions at two optimization levels on three target triples. The
[backend tests](../tests/Integration/backend.py) change the result of
one branch at a time. They require a concrete counterexample on the
narrow unsigned divide, full-width signed divide and addition paths.
These tests inspect the emitted objects. Cross-target proof checks do
not execute the target instructions on another device.

In 20 separate Ubuntu sanitizer stores, changing the upper limit of
the [loop test](../tests/Integration/loop_validation.py) from 65,536 to
65,537 invalidated the backend artifact. The original, changed and
cache-disabled validations each ran 11 solver checks per store. The
post-commit repeat reused seven queries and ran no solver checks. Its
artifact matched the changed and cache-disabled validations.

In the [profiling case](../tests/Integration/pgo.py), the Ubuntu
sanitizer build rejected the same alternative with the canonical
counterexample `[1, 0]` before and after the solver change.
Checking blocks of zero bits reduced the first request from 59 solver
checks to 23 in this workload. Each repeat reused 32 queries and ran
zero solver checks. The worker still linked three times and took 21
new timing samples.

A separate diagnostic run used `--solver-ms 500` to exercise incomplete
witness selection. The first request disproved the candidate with a
noncanonical witness. The second reused 31 queries and executed one,
establishing the canonical witness. Only the third reused all 32 queries.
The point at which the deadline expires depends on the host load.

The [finite-set oracle](#reproducible-counterexamples) checked 432
contracts from 12 seeds in each of the five builds. Each initial,
restarted and cache-disabled run agreed with the independently ordered
tuples. All five builds produced identical evidence digests for every
case, including mixtures of Boolean and signed arguments.

On Ubuntu, the supervisor saw a broken pipe with the old worker in the
[socket test](../tests/Integration/worker.py). The corrected worker
read the request and returned distinct errors for an unavailable Metal
backend and a mismatched worker fingerprint. The Linux GPU test checks
this failure path. It makes no claim about Metal execution on Linux.

### Companion workspace

With the matching GraphPkg workspace and its native dependencies installed,
run the two suites in sequence. Each uses a temporary catalog and private
fixture databases. The live checks start standalone children and open
loopback sockets. Set `BROWSER=1` with Playwright Core and Chromium
configured to include the optional browser checks.

```sh
(cd ../graphpkg/packages && JOBS=1 WORKERS=1 ./test.sh)
(cd ../graphpkg/packages && JOBS=1 WORKERS=1 SANITIZE=1 ./test.sh)
```

The local GraphPkg workspace supplied 170 public operations from 17
packages. A clean consumer's `stdlib.coverage` report included all 327
public operations across the workspace and the standard library.
All 327 had unit tests. Of these, 87 had proved contracts and 14 of
the proofs had restricted domains.

The development and sanitizer runs on both hosts checked 438 functions
and 1,677 obligations in the locked workspace. The initial build executed
3,992 queries and reused 20,867. It compiled 503 times, ran 1,800 tests
and replayed 499 calls. The audit reused all 24,859 queries. Every member
reported zero executions on that audit. Neither step made live calls.

The initial build made 164 solver checks on macOS and 166 on Ubuntu.
To locate the difference, we built the 44-release catalog separately
with `graphc stdlib build DIR --jobs 1` on each host. The two builds
matched on the catalog index, release identities and all 68 verification
reports after removing counters. Only `std.math@2.4.0` differed in work
performed, with 12 solver checks on macOS and 14 on Ubuntu. The two
additional checks match the maximum-index case above. The workspace
build verifies the catalog before resolving the pinned packages, which
include `std.math@3.0.0`. The workspace snapshots, locks and 17 member
summaries agreed, including all 34 solver checks for those members.

The [provider checks](rfcs/0147-native-import-coverage.md) covered 41
inline GraphC wrappers and nine TLS host callbacks across nine providers.
The Clang 22.1.8 source audit found 151 active provider and API pairs on
ARM64 macOS and 150 on ARM64 Ubuntu 24.04. Each platform rejected missing
declarations for `sqlite3_open_v2` and `SSL_accept`. Together the audits
covered all three platform guards. macOS used `posix_spawnattr_setflags`
and `setsockopt`. Linux used `posix_spawn_file_actions_addclosefrom_np`.

Run these checks inside the companion workspace to isolate the C adapters.

```sh
python3 tests/native_coverage.py --self-test --verbose
./tests/native_errors.sh
./tests/native_errors.sh --sanitize
```

The standalone children exercised transfer errors, process cleanup and
failed socket releases on both hosts. On Ubuntu each case also passed five
optimized runs with GCC 13.3 and glibc 2.39. The audit depends on the
target's active headers and reviewed C code. A passing replay supplies
no evidence that a system call or cleanup hook ran.

On the same locked Rally graph, a cached inspection and a cache-disabled
walk returned identical snapshots, lock digests, behavior reports and
per-operation grants. Each charged 163,641 expanded expression visits
under an explicit 180,000-visit policy. The report covered 354 functions,
1,298 obligations and 13 proved component properties. Eleven checks
allow arbitrary typed provider replies. Induction established the
score invariant. The competing-update check assumes atomic durable
commit and covers two attempts per writer. These proofs leave the SQL
engine, storage device and adapter implementation outside their scope.

| Locked `graph.app_obligations` | Queries reused | Compilations executed | Tests executed | Solver checks | Calls replayed | Live calls |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Warm | 3,045 | 0 | 0 | 0 | 0 | 0 |
| Cache disabled | 0 | 8,065 | 1,215 | 123 | 610 | 0 |

The warm `graph.app_test` call also reused 3,045 queries, including 177
obligation summaries. Compilation counts include repeated work on the
same dependency when caching is disabled.

The development and sanitizer builds agreed on the graph snapshot,
operation pins, lock and semantic obligations. In each preset the initial
build preview compiled 354 functions and ran 1,215 tests. The reviewed
build then reused 5,636 queries. The native receipts and executables
differed across presets because the adapters and host used different
instrumentation.

Three separate standalone SQLite commands exercised a snapshot, an
accepted write and a stale revision. Their traces matched nine operations.
The conformance policy rejected a requirement for `sqlite.prepare_bytes`,
which these samples never called. Other unobserved operations included
`sqlite.autocommit`, `sqlite.bind_bytes` and `sqlite.prepare_text`.
The TLS fixture checked six local connections, including an intentional
handshake timeout, a transport error and an aborted peer.

In each preset, 1,000 simultaneous loopback HTTPS connections shared one
worker. The client verified all responses and the server recorded zero
timeouts, overloads or transport errors. On macOS, Chromium exercised
scoring, refresh and JSON at 1280 × 860, 390 × 844 and 320 × 720, both
after restart and near the score limit.

A stylesheet edit changed one GraphC function while keeping its imports
pinned. The warm and cache-disabled builds each linked a new executable.
Within each preset they produced the same artifact, native receipt and
served stylesheet. The separate loopback checks exercised the executables.

| Rally stylesheet change | Queries reused | Compilations executed | Tests executed | Solver checks | Calls replayed | Live calls during verification |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Review edit | 2,692 | 1 | 13 | 0 | 28 | 0 |
| Warm build | 3,043 | 0 | 0 | 0 | 0 | 0 |
| Cache-disabled build | 0 | 8,206 | 1,215 | 123 | 610 | 0 |

## Milestones 23–25 — Checked composition, proof reuse and task groups

The [checked composition tests](../tests/Integration/checked_composition.py)
select SQLite calls from their interfaces and effects, check the selected
policy and run the resulting graph against a local adapter and recordings.
The [verified composition tests](../tests/Integration/verified_composition.py)
check the guard that permits division and reject an unsafe cleanup call.
The [workspace tests](../tests/Integration/workspace.py) import a
published subject and premise from another local package, check a
consumer projection and reject incompatible upgrades.

The [margin example](../examples/rally_margin) also runs without an
external catalog. The [task tests](../tests/Integration/tasks.py)
compare a clean build with a second build after changing the score
validator's error code, its exact contract and its examples. The
projection deliberately omits error numbers. The program still has to
establish that success requires two scores between zero and 999 and
that the returned difference is exact. The consumer's
`verify_contract` identity, inputs and output were unchanged. A
cache-disabled build produced the same artifact as the edited build.

| Margin build on macOS | Compilations executed | Tests executed | Solver checks |
| --- | ---: | ---: | ---: |
| Empty store | 3 | 10 | 5 |
| Revised validator, same projected property | 1 | 9 | 2 |

The [scheduler tests](../tests/Unit/TasksTest.cpp) include two producers
that must signal each other before either can finish. Other cases cover
failed isolation, malformed messages, child death, EOF before exit and
deadline cleanup. The worker and linked executable agree on the first
declared error, including races with a guard. A 16-stage chain carrying
64-word arrays reserves all 8192 logical channel bytes. A batch of 15
cases launches 255 children including joins. A 16th case exceeds the
256-launch request limit. Eight independent producers can occupy eight
worker slots. These observations establish no latency guarantee.

The seeded task test constructs 32 acyclic schedules with shared
inputs, fan-out and early error propagation. It checks 14 input pairs
per schedule, including signed integer limits. Across the default and
`-O2` builds, all 448 results matched an independent Python model of
wrapping arithmetic and declaration-order failure. The run included
158 error results. The test compares return values and total scheduled
work because completion order can change how many jobs are cancelled.

For the task starter, renaming a channel preserved both the schedule
digest and the artifact. Changing the deadline or worker limit produced
a different host schedule while reusing all compiled objects and value
proofs. Reversing the two producers changed the order of the calls in
the checked expression. That edit required one compilation and one
solver check. Each edit ran the entry test once. The subsequent warm
builds agreed with cache-disabled builds.

Use the following commands after building the development preset. The
last two require the sibling GraphPkg checkout and a local source catalog
from `./build.sh --locked` in its packages directory. Only use `--live`
with a trusted checkout. It authorizes compilation of the selected
SQLite adapter in a private project.

```sh
ctest --preset dev -R 'TaskGroup|TaskRuntime|WorkerReply|ObligationSummary|api.tasks|acceptance.checked_composition'
python3 examples/rally_query.py
python3 examples/rally_query.py --live
```

The [Rally query](../examples/rally_query.py) composes three steps from
`db.sqlite@4.0.0`. It opens the database, queries one integer with a
bound key and closes the handle. Ten recordings cover seven SQLite
operations, including a second step to detect duplicate rows, failed
cleanup and preservation of the first error.

Four standalone queries returned `{"ok":8}`, `{"ok":5}`, `{"error":101}`
for a missing key and `{"ok":0}` for a stored zero. Replay after deleting
the database reproduced all four Results. A separate parallel command
consumed only the returned values. The worker and the standalone program
both returned a margin of 3, error 101 for a single missing score and
error −4 for two failures.

| SQLite query build | Queries reused | Compilations executed | Tests executed | Solver checks | Calls replayed | Summaries reused | Direct walks |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Warm | 526 | 0 | 0 | 0 | 0 | 10 | 0 |
| Cache disabled | 0 | 860 | 212 | 6 | 423 | 0 | 3 |

Both builds agreed on the artifact, native receipt and application
obligations. Repeated work in the cache-disabled run counts every
execution. These are replay and local integration results. The margin
proof makes no assertion about SQLite, host scheduling or transaction
isolation.

A separate `stdlib.compose` check compared the complete resolution
before and after a warm repeat and a cache-disabled request. It was
identical within each macOS preset. Development and release produced
the same manifest. The sanitizer manifest differed in six unit-test
evidence keys and the entry ID derived from those keys. The
[test query](../lib/Verification/Tests.cpp) pins the worker identity,
including instrumentation. All six evidence artifacts agreed.

### Host and package checks

Both ARM64 hosts used LLVM and MLIR 22.1.8. The sanitizer runs used
ASan and UBSan with `UBSAN_OPTIONS=halt_on_error=1`. Linux required the
post-link syscall filter, including in producers and joins. The Linux
sanitizer run used a clean source archive and an empty build directory.
The extended task tests also passed individually in all five configurations.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | ---: |
| macOS | Apple Clang 21 | dev | 486 |
| macOS | Apple Clang 21 | release | 486 |
| macOS | Apple Clang 21 | sanitize | 485 |
| Ubuntu 24.04 | GCC 13.3 | release | 489 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 488 |

The installed macOS release also passed the [task starter](../README.md#run-a-parallel-command)
in an empty directory with a fresh home and no configured package
catalog. The install prefix and project paths contained spaces. The
worker and standalone executable returned 42 for the starter and
`{"ok":3}` for the two example scores. Both standalone receipts reported
three starts and a peak of two children.

An independent C++ consumer linked the installed `GraphC::API` and
used `GraphC::runner` to execute two copies and a sum. On a second
process launch, verifying the three tests started zero jobs. Executing
the entry started three jobs and returned 39 again. The Linux and macOS
Rally runs also agreed on the policy, margin schedule, results and
reuse counts. Their SQLite selections had different entry identities.

The four scheduler tests passed 25 consecutive times on both the macOS
release and Linux sanitizer builds. The Linux filter probe also passed
25 times. An earlier incremental Linux test binary contained an old
scheduler object because a copied source file retained an older
timestamp. The malformed Result test caught it. Rebuilding the test
object fixed that mismatch. Use a fresh build directory when copying
sources with preserved timestamps.

The sibling package suite passed with the macOS development and
sanitizer builds and the Linux GCC release. It checked the 17 local
releases, the Rally migration, 1,000 concurrent TLS clients and
agreement between the edited, warm and cache-disabled builds. The
Linux audit reused 17,015 queries without executing a compilation,
test, solver check or external call.

In a separate GraphC development run with concurrent suites, one
connection reset during the 1,000-client service test. The unchanged
test passed in isolation with 1,000 responses, zero timeouts and zero
overloads. It also passed in the full development and sanitizer reruns.

## Milestones 22, 27 and 28 — Applications and checked packages

Run the compiler tests from the GraphC checkout. The package checks
use a sibling GraphPkg workspace with the 17 local releases, an
OpenSSL 3 installation, SQLite 3.37 or newer, jq, Node.js and loopback
networking. The live tests use private temporary directories and separate
executables. No publication or public network service is required.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
cmake --preset sanitize
cmake --build --preset sanitize
UBSAN_OPTIONS=halt_on_error=1 ctest --preset sanitize
cd ../graphpkg/packages
./test.sh
SANITIZE=1 ./test.sh
```

### Applications, checked outcomes and lifetimes

The [application workflow](rfcs/0065-application-projects.md) starts in
an empty directory. `tests/project.sh` creates a checked service, adds
`web`, `db.sqlite` and `http.client` from the local catalog and checks the
locked graph. A read-only MCP session discovers the directory and returns
the same policy, snapshot and service action. The isolated run produces
a bind action with no live I/O. Only an explicit standalone launch
listens on loopback. GET and HEAD both returned 200 with a representation
length of 19. Warm, cache-disabled and restored executables were byte
identical on the same host. The restore copied the sources and lock
without the database or generated catalog.

The [lifetime tests](../tests/Integration/resource_lifetimes.py) reject
stale aliases, leaked owners, invalid transitions and inappropriate
release or reuse. The [application tests](../tests/Integration/obligations.py)
cover pending Results, conditional outcomes, tasks, transactional ordering,
controlled retries, units, information flow, capacity and deadlines. A
failed join reports obligations for both arms. A failing example retains
its evidence alongside the semantic failure on warm and uncached inspection.
When `each` iterates over Results, the checker rejects an unchecked
element even with an empty fixture. A guarded sum checks the element and
Result accumulator separately. The tests cover success, failure and the
zero-iteration case.
Detached links recheck [approved operation rules](rfcs/0074-checked-package-links.md)
on the selected entry. A test recording grants no host authority.

The [SQLite composition](semantic-library.md#compose-a-native-package)
returns a selected read value after cleanup. Changing a pinned return
source, suffix fixture or resource bound invalidated the affected
selection in both cache modes. The package example adds prepare, bind,
step and finalize. Its plan identifies discarded statuses. Rally checks
the actual query outcomes and cleanup on normal exits.

### Verification and reuse

The local catalog exposes 167 operations, 857 package-local tests and
17 proved scalar contracts. With 11 bundled dependencies the combined
graph contains 406 functions and 1,294 obligations. The first workspace
build can reuse checks performed earlier in the same process. Installing
the combined lock in another empty store has a separate cache.

| macOS development run | Queries reused | Compilations executed | Tests executed | Solver checks | Calls replayed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Clean workspace build | 14,039 | 407 | 1,231 | 89 | 322 |
| Audit after the contract verifier update | 16,939 | 0 | 0 | 89 | 0 |
| Warm workspace audit | 17,015 | 0 | 0 | 0 | 0 |
| Fresh installation of the combined lock | 0 | 406 | 1,226 | 87 | 322 |
| Warm service starter | 2,064 | 0 | 0 | 0 | 0 |
| Starter with `--no-cache` | 0 | 3,475 | 784 | 72 | 275 |
| Rally stylesheet edit | 2,322 | 1 | 13 | 0 | 16 |
| Warm edited Rally | 2,338 | 0 | 0 | 0 | 0 |
| Edited Rally with `--no-cache` | 0 | 6,149 | 971 | 75 | 327 |

There were zero live external calls in these verification runs. The
uncached counts include repeated compilation queries. The warm and
fresh edited builds agreed on the artifact, native receipt and served
CSS bytes. The locked Rally service checks 327 functions and 1,023
obligations with one live database owner at a time. Its static call
summary budgets up to 18 column reads for the nine-iteration history
scan. The ninth iteration checks for overflow before reading columns.
The launcher retains the tighter 16-read ceiling. The live migration
tests exercise the full eight-entry limit.

For an independent SDK check, start in the GraphC checkout and install
the release preset into a fresh prefix. Use a clean package source
tree without generated files. Both paths may contain spaces.

```sh
cmake --preset release
cmake --build --preset release
prefix="$(mktemp -d)/GraphC SDK"
cmake --install build/release --prefix "$prefix"
export PATH="$prefix/bin:$PATH"
export GRAPHC="$prefix/bin/graphc" GRAPH_MCP="$prefix/bin/graph-mcp"
cd ../graphpkg/packages
graphc package build --locked --jobs 1
graphc package audit --jobs 1
graphc package test --no-cache --jobs 1
./tests/project.sh
./tests/reader.sh
```

The installed macOS release, the development build and the release
and sanitizer builds on both hosts produced the same snapshot, lock
and 17 member identities. The installed SDK's cache-disabled
package test ran 20,044 compilation queries, 6,255 tests and 837 solver
checks. It replayed 736 calls with zero live calls and zero query reuse.
These counts include repeated checks of common dependencies.

During parallel validation the previous verifier sometimes timed out
on `std.math.sum4_x86_64` during a workspace edit or an uncached
installation. Those answers were inconclusive and ineligible for reuse.
On macOS with Z3 4.16.0 the exported violation query used 1,284,827 Z3
resource units with the default rewriter and 220 with `bv_sort_ac`.
Both returned unsatisfiable. These measurements are specific to that
formula and solver version.

After [the contract verifier update](rfcs/0077-integer-reduction-proof-cost.md),
rechecking the installed operation performed one solver check and reused
six queries, with zero tests or compilations executed. A second check
reused all seven queries. Fresh verification ran the two tests and one
solver check, producing the same evidence. The exported SMT bytes were
identical across the change. The new regression also substitutes a
duplicate operand and replays the resulting counterexample.
For the full installed workspace, the first audit after the update
reran 76 verification queries with 89 solver checks. The lock, graph
and compiled units were unchanged.

### Live checks and portability

The five system packages exercised bounded file transfers, exclusive
creation, environment flags, clocks, random bytes and process status
including timeout. The ID reader combines a single granted file read
with three pure standard library stages discovered by signature. Its
seven live cases include malformed bytes, range errors and missing or
oversized files. Replays ran with no filesystem grant. Local tests
exercised DNS, IPv4 and IPv6, TCP deadlines, split reads, HTTP framing,
WebSocket upgrades, masked frames, UTF-8 validation and close exchanges.
The outbound HTTP client uses cleartext and a bounded response. WebSocket
frames are unfragmented. These tests establish observations about the
reviewed adapters and fixtures. They do not prove external behavior.

The HTTPS checks cover persistent scores, concurrent requests, rejected
writes, failed migrations and restarts. A separate upgrade check used the
previous Rally executable with `db.sqlite@2.0.0` for the first 44 HTTPS
connections. After twelve concurrent updates, the checked service with
`db.sqlite@3.0.0` opened the same private database. The score was still 12.
It rejected the old session, then applied a fresh visitor's decrement to
11. Both executables matched their build receipts.

Chromium exercised both ordinary and maximum scores at widths 1280, 390
and 320. In separate load tests on macOS and Ubuntu ARM64 the service
held 1,000 established TLS peers and delivered 1,000 verified replies,
with zero timeouts, overloads or transport errors.

Independent hosts produced identical 2,404-node Rally archives. Each
imported the other's archive, ran 971 tests, replayed 327 calls and
rejected the foreign link target. Local relinking reused 2,338 queries
and passed the live HTTPS checks. To repeat the exchange, export the
locked service snapshot and run `tests/portable.sh OTHER_ARCHIVE OTHER_LINKS`
in the other workspace with its local build available.

### Application and package test suites

Both ARM64 hosts used LLVM and MLIR 22.1.8. The final compiler suites
passed with the default solver limits. The separate GraphPkg suite
also passed with the release and sanitizer tools on both hosts,
including the live TLS load and incremental comparison. The compiler
and package logs contained no ASan or UBSan findings.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | ---: |
| macOS | Apple Clang 21 | dev | 467 |
| macOS | Apple Clang 21 | release | 467 |
| macOS | Apple Clang 21 | sanitize | 466 |
| Ubuntu 24.04 | GCC 13.3 | release | 469 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 468 |

All nine adapters passed C11 syntax checks on both hosts with
`-Wall -Wextra -pedantic -Werror`. Reformatting the seven new adapters
preserved their optimized assembly on macOS. Each old source approval
was rejected before an object was written. The reviewed source hashes
changed independently of the grants and obligation policies.

## Phase A, milestones 20, 21 and 26

Run the [structured graph](rfcs/0062-structured-flow.md),
[external buffer](rfcs/0063-bounded-native-transfers.md) and
[workspace](rfcs/0064-package-workspaces.md) tests after building the
corresponding preset.

```sh
ctest --preset dev -R '^api[.](flow|buffers|workspace)$'
ctest --preset sanitize -R '^api[.](flow|buffers|workspace)$'
cd ../graphpkg/packages
../../graphc/build/dev/graphc package build --locked
../../graphc/build/dev/graphc package audit
./test.sh
SANITIZE=1 ./test.sh
```

The eight local packages provide 122 public operations, 605 local tests
and nine proved scalar contracts. Rally imports 102 local exports and
adds 35 tests and one proved contract. Verification uses recorded calls.
The separate live checks rely on the operator's grants, adapters,
OpenSSL 3 and SQLite 3.37 or newer.

The workspace builder reproduced all eight artifact digests obtained
with the previous build scripts after the SQLite 2.0 migration. The
locked workspace checked 333 functions and 988 obligations in the
combined graph. Totals below include building dependencies and checking
members independently. Even a clean workspace can reuse results produced
earlier in the same build.

| macOS development run | Reused queries | Compilation executions | Test executions | Solver checks | Replayed calls |
| --- | ---: | ---: | ---: | ---: | ---: |
| Empty workspace cache, locked build | 12,159 | 334 | 938 | 76 | 230 |
| Audit of the same workspace | 14,526 | 0 | 0 | 0 | 0 |
| Rally stylesheet edit | 2,255 | 1 | 13 | 0 | 16 |
| Warm build of edited Rally | 2,271 | 0 | 0 | 0 | 0 |
| Edited Rally with `--no-cache` | 0 | 6,090 | 929 | 70 | 318 |

The edited application's artifact, native receipt and live output
agreed across warm and uncached builds. All rows recorded zero live
external calls during verification. The database checks separately
transferred a 16 KiB BLOB and 10 KiB of UTF-8 through the v2 adapter.
A linked command recorded seven native calls. Replaying them with no
SQLite adapter reproduced the owned result after closing the database.
On a copy of the previous GraphC installation, `package update --preview`
rejected the change to the SQLite 2.0 native trust boundary with
`package_interface`. The installed snapshot and receipt stayed unchanged.
These observations do not establish correctness of the external libraries.

The workspace regression also changes only a reviewed adapter source
and its pin. The stale build review fails. A warm audit of the same
graph runs no tests. Fresh verification replays the test once per
member and once for the combined graph. Both runs produce identical
locks and snapshots. Rebuilding the CLI with the adapter symbol check
preserved all 14,526 reusable queries in the previous workspace cache.

Rally uses named blocks for migration, score changes and queries.
Together the three compact JSON payloads fell from 5,655 bytes to 2,713
bytes. The live checks exercised concurrent updates, restart, transaction
failure, a busy writer and migration drift. With JavaScript disabled,
Chromium exercised both forms, refresh and JSON at widths of 1280, 390
and 320 pixels. The loopback client held 1,000 established TLS sessions
and verified 1,000 responses with no timeouts or transport errors.

On macOS a separate, temporary SDK installation built a source-only
copy of the workspace. All 18 package objects matched the development
catalog byte for byte. The two adapter objects, GraphC artifact, native
resolution and 2,327-node Rally snapshot matched the development build.
Changing directories from `/tmp` to `/private/tmp` kept the same catalog
and all 14,526 query hits. A scoped SQLite preview reported just the
two local database packages and no removals.

In another empty directory, the installed MCP server applied a local
dependency edit reviewed in the CLI. The CLI then applied an MCP review
adding `html` from the eight-member workspace catalog. A warm audit
checked the resulting three-package lock with 260 reused queries and
zero test executions. No application database was created.

With the installed release, `graphc package test --no-cache` produced
the same eight member digests and snapshots, combined graph and 18-package
lock as the warm audit. It reused zero queries and executed 14,872
compilations, 5,118 tests and 764 solver checks. It replayed 469 external
calls without invoking a live provider. These counts include repeated
work across the independently checked dependency closures.

Independent macOS and Ubuntu ARM64 builds exported byte-identical
Rally archives. Each host imported the other archive, ran 929 tests,
replayed 318 calls and rejected the foreign target before writing an
executable. Relinking with local adapter objects reused 2,271 queries
and ran the live service checks successfully. Repeat this exchange
with `tests/portable.sh OTHER_ARCHIVE OTHER_LINKS` in the package workspace.

The sanitizer builds of both the toolchain and the two local adapters
also passed the live package, load and incremental checks on both ARM64
hosts. The package logs contained no ASan or UBSan findings.

### Phase A test suites

Both ARM64 hosts used LLVM and MLIR 22.1.8. The full sanitizer logs
also contained no ASan or UBSan findings. An earlier concurrent macOS
development run hit solver timeouts under load and ran a new workspace
assertion against an older binary. The final suites used rebuilt tools
and limited concurrency with the original verification budgets.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | ---: |
| macOS | Apple Clang 21 | dev | 462 |
| macOS | Apple Clang 21 | release | 462 |
| macOS | Apple Clang 21 | sanitize | 461 |
| Ubuntu 24.04 | GCC 13.3 | release | 464 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 463 |

## Milestones 17–19, HTTPS, web handlers and SQLite

The [transport tests](../tests/Integration/transport.py) use a small
nonblocking test adapter. Check the [host ABI](rfcs/0061-service-transports.md)
without requiring a TLS installation by running

```sh
ctest --preset dev -R '^(NativePackage|Service)[.]|^acceptance[.](service|native_bindings|transport)$'
```

The packages are in the separate `../graphpkg/packages` workspace.
With that workspace, OpenSSL 3, SQLite 3.37+ and the two GraphC builds
available, run

```sh
cd ../graphpkg/packages
./test.sh
SANITIZE=1 ./test.sh
```

The eight local releases expose 121 operations. There are 603
package-local tests and nine proved scalar contracts. The Rally application
adds 35 tests and one proved contract. Verification replays native calls.
The linked applications below ran separately with operator grants.
The adapters, OpenSSL and SQLite remain trusted dependencies.

The package workspace returned all 121 public capabilities through
paginated `stdlib.search`. Rally returned 101 from its five direct local
dependencies. The MCP checks also found a TLS predicate by implication,
excluded an output writer for a pure request, denied an untrusted native
call and retained the launch and verification obligations of a five-step
SQLite plan.

### Observed behavior

- The TLS fixture negotiated HTTP/1.1 over TLS 1.2 and 1.3. It also
  served TLS 1.3 without ALPN, rejected an HTTP/2-only offer, timed
  out a silent peer and delivered the expected 65,623-byte responses.
  The client checked the certificate and hostname.
- On macOS and Linux ARM64 the load client held 1,000 established TLS
  connections before sending the requests. Both supervisors recorded
  1,000 handshakes, 1,000 established peers at peak, four active workers
  at peak and zero timeouts, overloads, aborts or transport errors. All
  1,000 responses matched on each host. These observations apply to the
  loopback workload.
- A separate live run persisted twelve concurrent score changes, rejected
  a different visitor's token and checked state after restarting the
  service. Chromium exercised both forms, refresh and JSON with JavaScript
  disabled at widths of 1280, 390 and 320 pixels. The standalone SQLite
  tests covered bound values, typed columns, transaction rollback,
  migration drift and a failed deferred commit.
- With the `sqlite3` CLI available, the fixture held a second writer open.
  Readers saw committed data and the competing update returned 503. The
  service rejected a 1,000th point with 409 and a missing row with 503.
  A changed migration checksum prevented the listener from opening.

### Portability and incremental evidence

Independent exports on macOS and Ubuntu ARM64 produced identical
2,321-node archives. Each host imported the other archive, rejected its
link configuration with `target` before writing an executable, linked
the local adapters and passed the live application checks. Use
`tests/portable.sh OTHER_ARCHIVE OTHER_LINKS` in the package workspace
to repeat the exchange.

The following counters are from the macOS development build. The edit
changed one color literal in a disposable copy of the application's graph.
The two subsequent builds agreed on the graph artifact, native receipt and
live response bytes. Both linked once. No live calls ran in verification.

| Stage | Reused queries | Compilation executions | Test executions | Solver checks | Replayed calls |
| --- | ---: | ---: | ---: | ---: | ---: |
| Import original archive into empty store | 0 | 322 | 927 | 61 | 342 |
| Verify stylesheet edit | 2,253 | 1 | 13 | 0 | 16 |
| Warm build of edited graph | 2,269 | 0 | 0 | 0 | 0 |
| Edited graph with `--no-cache` | 0 | 6,167 | 927 | 70 | 342 |

These are execution counts for the application and its full dependency
closure. The uncached build can repeat a query within one invocation.

### Full suites for the transport extension

Both ARM64 hosts used LLVM and MLIR 22.1.8. The sanitizer runs also
instrumented the package adapter objects. No ASan or UBSan findings
appeared in the GraphC or live package test logs. Recompiling the two
adapters against a temporary macOS release installation produced the
same object bytes as compiling against the checkout.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | ---: |
| macOS | Apple Clang 21 | dev | 457 |
| macOS | Apple Clang 21 | release | 457 |
| macOS | Apple Clang 21 | sanitize | 456 |
| Ubuntu 24.04 | GCC 13.3 | release | 459 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 458 |

## Milestones 15–16, concurrent services and native packages

Run the focused checks after building either the `dev` or `sanitize` preset.

```sh
ctest --preset dev -R '^(NativePackage|Service)[.]|^acceptance[.](service|native_bindings)$'
```

The [load driver](../examples/service_load.py) connected 1,000 loopback
clients before sending their distinct requests to the
[HTTP server](../README.md#build-a-standalone-http-server). Both macOS
and Linux ARM64 sanitizer runs recorded 1,000 simultaneously open sockets,
four active workers at peak, 1,000 matching responses, zero timeouts and
zero buffer overloads. This measures a particular workload. It gives no
latency or throughput guarantee.

A second macOS run sent 40 groups of 32 fragmented requests through the
same supervisor. All 1,280 echoes matched. The peak retained payload was
1,739 bytes against an 8,192-byte limit. Sampling TCP descriptors at
startup and after 32, 320, 640, 960 and 1,248 responses found only the
listener between groups.

The [scheduler tests](../tests/Integration/service.py) also checked that
32 concurrent requests produced 32 distinct increments with shared state.
With private state, a second handler finished while the first exhausted
its compute deadline. Two peers could not use each other's live tokens.
Exceeding the output budget discarded both the result and the tentative
state change. Terminating a service with one busy and one idle peer
closed both sockets within the test's three-second limit.

### Transfer a native package across hosts

On macOS ARM64 and Ubuntu ARM64, independently build the
[SQLite example](../README.md#link-a-native-package) and export its
application with `graphc snapshot export "$work/sql/app.sqlite" "$work/app.gcs"`.
Copy the other host's archive to `"$work/other.gcs"`. Use the local
operator configuration and adapter for the imported application.

```sh
cmp "$work/app.gcs" "$work/other.gcs"
cli=build/dev/graphc
"$cli" snapshot import "$work/import.sqlite" "$work/other.gcs" --allow-spec-changes
"$cli" build "$work/import.sqlite" --policy tested --native "$work/sql/links.json" --exe "$work/linked"
"$cli" build "$work/import.sqlite" --policy tested --native "$work/sql/links.json" --exe "$work/fresh" --no-cache
"$work/linked" --grant sqlite.open --grant sqlite.put --grant sqlite.get --grant sqlite.close 42
```

The 28-node archives matched byte for byte. Both hosts selected release
`611c3d23a625c9aa4e6dc79caea928fb398ae1bdfa2736c280e79a5634420d8c`.
Each rejected the other host's link configuration with `target` before
creating an executable. The adapter hashes, native receipts and graph
object sets differed between platforms.

| Stage on each receiving host | Compilation executions | Test executions | Replayed calls |
| --- | ---: | ---: | ---: |
| Import into an empty store | 5 | 5 | 8 |
| First build after import | 0 | 0 | 0 |
| Second build | 0 | 0 | 0 |
| Build with `--no-cache` | 14 | 5 | 8 |

Within each host the three builds agreed on the snapshot, graph artifact
and native receipt. Each build linked once. The resulting programs ran
as separate processes against local SQLite 3 and returned `42` and both
signed 64-bit endpoints. No live call ran during verification. The
[binding tests](../tests/Integration/native_bindings.py) also exercised
concurrent SQLite service steps, automatic cleanup, expired handles,
changed objects, missing grants and package upgrades. These checks cover
the examples and recordings. The [adapter and its dependencies](rfcs/0060-native-package-bindings.md#trust-and-verification)
remain trusted.

On both platforms a C++20 adapter compiled against the installed
`NativeBinding.h` and linked to the [sensor graph](../examples/sensor.json).
Using `c++` on macOS and `stdc++` on Linux, both executables converted an
adapter reading of 20 °C to 68 °F and 100 °C to 212 °F.

### Full suites

Both ARM64 hosts used upstream LLVM and MLIR 22.1.8. The sanitizer logs
contained no ASan or UBSan diagnostics. Earlier simultaneous runs under
heavy CPU load timed out while checking package proofs. The following
runs used one suite at a time with unchanged solver limits.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | ---: |
| macOS | Apple Clang 21 | dev | 455 |
| macOS | Apple Clang 21 | release | 455 |
| macOS | Apple Clang 21 | sanitize | 454 |
| Ubuntu 24.04 | GCC 13.3 | release | 457 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 456 |

## Milestones 12–14, TCP services and HTTP

The [service example](../README.md#build-a-standalone-http-server)
authors a graph through MCP. To repeat the focused tests on a
development build, run the following command.

```sh
ctest --preset dev -R '^Service[.]|api[.]project|acceptance[.](service|http|standard_library)'
```

The [catalog](../tests/Integration/standard_library.py) now contains
26 releases. All 24 earlier package digests are unchanged. The ten
default packages expose 133 implementations. The tested policy checks
154 functions with 328 worker test obligations and 46 contracts.
Seven generic declarations retain their separate proofs. Restoring
the previous bootstrap lock preserves the eight-package selection.
The [reviewed upgrade](upgrade.md#add-tcp-and-http-to-an-existing-project)
compiled 31 added functions and executed 105 new tests in preview.
Applying the same plan reused the results.

The [frame tests](../tests/Unit/ServiceTest.cpp) check the event and
action tags, record offsets, a full-width unsigned token and the limit
on inline state. The [service suite](../tests/Integration/service.py)
checks the following behaviors in separate processes.

| Check | Observation |
| --- | --- |
| Discovery | A type and result predicate for a send record at 5,000 ms selected a single implementation. Zero and 60,001 ms selected none. |
| Authority | Missing, duplicate and malformed grants failed. A stale handle, a modified nonce and a listener substituted for a peer could not dispatch a send. |
| Persistence | Inline and nested owned state survived connections. A guard after emitting, an invalid action and an overlong step each discarded the tentative update and bytes. |
| TCP | Fragmented input, a half-close, an idle peer, a stalled reader and shutdown during an 8 MiB send exercised partial I/O and deadlines. A 1 MiB upload to a 64 KiB route received 413. |
| Resource assumptions | A service calling the [two-word writer](../examples/stdlib/bounds.py) sent `12 34 ab cd` with a 50-byte arena. Both executable modes refused 49 bytes with caching enabled and disabled. |
| Invalidation | A same-length HTML change recompiled the entry and executed its six tests with zero solver checks. Both versions matched their own uncached object sets. The original executable still served its original HTML after removal of the project. |

The [HTTP fixtures](../tests/Integration/http_protocol.py) compare 96
seeded binary messages against independently computed offsets, paths,
headers, queries and bodies. Every shorter prefix of one fixed-length
and one chunked request was incomplete. Tests cover size boundaries,
ambiguous framing, all 256 octet values through percent decoding, field
validation and byte-exact response lengths. These are empirical checks.
The [HTTP RFC](rfcs/0058-http.md) lists the supported subset and the
three proved local properties.

On macOS and Ubuntu ARM64, the installed release executables initialized
fresh projects and authored the example from a subdirectory with `PATH`
set to a nonexistent directory. All 26 package files, the index, source
configuration and lock matched byte for byte between the two systems.
The catalog index was
`2a693f671a1ba5a4087b5873a639ecca47ffeba9509164cd080afd7f86f218ea`.

On each system the tested `-O2` build and its uncached repeat produced
the same 33 graph objects. The cache-disabled run performed 334 test
executions and 78 solver checks. Another warm build executed zero tests,
solver checks and compilations. Every build ran the linker once. All
three binaries matched byte for byte **within each system** and served
the UTF-8 page, a counter, a decoded query and a binary echo with an
empty environment. The macOS executable linked to `libSystem`. The Linux
executable needed only `libc` and the system loader.

A separate loopback run used one supervisor for 257 connections,
alternating count, URL echo, binary POST and HEAD. The last response
reported 256 previous successful sends. The supervisor held one TCP
descriptor both at startup and after the first 256 peers closed.
An external C++20 program linked with the installed `GraphC::Runtime`
target and checked both service signatures.

Both ARM64 hosts used LLVM and MLIR 22.1.8. The sanitizer builds
instrumented the service's C host at link time. On both hosts the
`-O2` service referenced ASan and UBSan runtime symbols and passed
the live HTTP checks. Neither full sanitizer log contained an ASan
or UBSan diagnostic.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | ---: |
| macOS | Apple Clang 21 | dev | 448 |
| macOS | Apple Clang 21 | release | 448 |
| macOS | Apple Clang 21 | sanitize | 447 |
| Ubuntu 24.04 | GCC 13.3 | release | 450 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 449 |

## Milestones 9–11, project discovery and static text

The [semantic library walkthrough](semantic-library.md) starts with
`graphc init`. The following commands repeat the focused checks after a
[development build](../README.md). Run the extended stream check with a
release build.

```sh
ctest --preset dev -R 'SemanticLibrary|ResourceBounds|Equivalence[.]|Output[.]|api[.](project|output)|acceptance[.](standard_library|semantic_library|verified_composition|semantic_generics|resource_bounds)'
python3 tests/Integration/group_jsonl_test.py --bin build/release --extended
```

### Reuse and proof scope

At this milestone the [catalog test](../tests/Integration/standard_library.py)
checked all 24 release digests, including the 2.3 generic declarations.
A second build disabled caching and verified that the complete index
was identical. The eight direct dependencies exposed 109 public
functions. Installation checked
123 functions with 223 test obligations and 36 contracts. Seven generic
declarations have separate proofs. On macOS, repeated offline verification
executed zero tests, solver checks or compilations. A cache-disabled run
executed 223 tests, 64 solver checks and 412 compilations. All 259 result
records matched the warm run, including keys, artifact digests and details.

| Check | Result |
| --- | --- |
| [Multi-input composition](../tests/Integration/verified_composition.py) | The four-call wrapper proves the closed ID schema over the immutable input snapshot and two bounds. The worker checked 16 file cases and 128 arithmetic inputs. Shared arithmetic subexpressions become a single call. |
| [Generics](../tests/Integration/semantic_generics.py) | The same theorem supports 375 triples across `i8`, `u8` and `u64`. Tests also cover 131 interval cases, inline record selection and a 2,002-element `i16` scan. Invalid parameter roles, empty domains and unsupported types are rejected. |
| [Proof scope](../tests/Integration/semantic_library.py) | Proposals and pinned replay distinguish structural compatibility, guard safety and a checked postcondition. Requests with no result law keep the behavior obligation. Compact pins preserve size, memory and provider assumptions. A passing integration test leaves a missing unit fixture visible under the tested policy. |
| [Invalidation](../tests/Invalidation/SemanticLibrary.cpp) | A change to selected evidence, wiring, proof premises or the specialized body cannot pass as the old resolution. Unrelated alternatives leave the selected program unchanged. |
| [Bounds](../tests/Invalidation/Bounds.cpp) | Changes to a used size or a callee invalidate the affected analysis. Recursion, expansion limits and integer overflow cannot satisfy a numeric constraint. |

The semantic demonstration gave all 12 expected decisions, including
eight deliberate rejections. Its pinned numerical program had 100% warm
compilation and verification reuse. Cache-disabled replay regenerated the
same objects and evidence. These rates describe the demonstration inputs.

The walkthrough's `numeric.sum` and ID reader manifests were replayed
with the development and release CLIs against the same temporary store.
Both returned identical selections with and without caching. Each warm
replay executed zero queries, tests and solver checks. With caching
disabled, the sum used 4 solver checks and 2 test executions. The ID
reader used 13 solver checks and 28 test executions.

The [replacement check](../tests/Integration/semantic_generics.py)
changes the solver timeout and confirms that the previous proof pin
is stale. The [reviewed update](upgrade.md#recheck-a-pinned-program)
changes only the environment binding. Replaying the new pin succeeds
with both cache modes and preserves the interval result.

### Resource checks

The [resource suite](../tests/Integration/resource_bounds.py) checks the
following per-invocation upper bounds. The worker runs the examples
separately. A graph step counts typed operations and iterations. These
counts give no guarantee about native instruction count or elapsed time.

| Program | Arena bytes | Allocations | Graph steps | Additional checks |
| --- | ---: | ---: | ---: | --- |
| Two buffered `u16` writers | 50 | 2 | 47 | The wrapper proves the four output bytes, peak and cleanup. All 49 worker cases reached the proved peak. A 49-byte budget was refused. |
| Two scans of a shared `i16` vector and a subtraction | 176 | 1 | 453 | One import, at most 32 iterations and 67 comparisons. Limiting only the second scan to 15 iterations failed at that call. |

A heapsort of up to 20 integers has a static upper bound of 240 comparator
calls. The wrapper's size check adds one comparison. For a UTF-8 round
trip, the 298-byte bound includes the input and both retained buffers.
Both examples keep the missing end-to-end law explicit. A growing byte
buffer with a static UTF-8 prefix stayed within its conditional memory
and output bounds on 118 worker inputs.

### Verification budget

A [nested-loop equivalence check](../tests/Verification/Equivalence.cpp)
exceeded its 90-second limit on Ubuntu while expanding a formula that
could never fit. The translator now checks a [lower bound on expansion](rfcs/0015-local-values-and-folds.md#verification)
before building the repeated terms. A request with three nested 64-step
folds returned `unsupported` with zero solver checks in both builds. A
repeat measurement on the same host took 33.2 seconds before the change
and 0.006 seconds after it. These are elapsed times for that request.
Tests accept a formula charging exactly 65,536 slots, reject one extra
slot, and check that a zero-limit fold still evaluates its initializer.

### Launchers, portability and full suites

[Project tests](../tests/Integration/project.py) exercise simultaneous
startup, zero-argument MCP discovery, no writes during handshake or tool
listing, initialization, repeat initialization and restoration from a
portable lock. [Output tests](../tests/Verification/Output.cpp) cover a
1 MiB literal, embedded zeros, byte-level edits and overflow. The
[HTML example](../examples/html.json) emits two 141-byte pages. Tests
compare each page in full. Its contract checks length, return value and
a distinguishing byte. The [MCP test](../tests/Integration/output.py)
registers the local writer, discovers it by these properties, and proves
the positions of both status marks after two calls. It checks all four
page pairs in the worker and rejects a 281-byte limit on the combined
282-byte output. Pinned replay needs no new solver checks or test runs.
In a separate fresh project the no-argument MCP server and CLI
rendered identical 128,988-byte HTML, including after a server restart.
Static analysis reported zero arena allocations. Foreign-target checks
emit objects only. For the interval example, replay still reports
all three unverified target fixtures.

Both hosts used ARM64 and the standalone LLVM and MLIR 22.1.8 packages.
Sanitizer builds enabled ASan and UBSan.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | ---: |
| macOS | Apple Clang 21 | dev | 444 |
| macOS | Apple Clang 21 | release | 444 |
| macOS | Apple Clang 21 | sanitize | 443 |
| Ubuntu 24.04 | GCC 13.3 | release | 446 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 445 |

The installed release tools ran outside the checkout with `PATH` set to
a nonexistent directory. Both machines produced byte-identical artifacts
for all 24 releases and index
`2e24aafa2e8b83d92ffbf59118f600492e24a6415fd3c53480c05208afda5965`.
Each discovered the nested project, selected a stable sort by contract,
replayed the two-writer program and rendered both HTML branches.

An external C++ consumer linked against the installed macOS SDK and
returned `42` twice. The first run compiled and tested the function and
checked equivalence. The second reused all three results.

The 100 MiB JSON Lines workload processed 819,200 records in 50 chunks
and 512 drain calls. Both releases produced 7,844,608 bytes with digest
`f9339197f1f9b14ff89c742dda5c44ed8fa083617f43b87e1de8d6cef67edec2`.
The observed peak was 8,640,376 bytes within the 9 MiB arena. This is
a measured workload, separate from the per-invocation static bounds.

## Initial semantic library (18 releases)

Run the public CLI and MCP checks with a local catalog and no remote
registry. The larger JSON Lines run is separate from the CTest suite.

```sh
ctest --preset dev -R 'SemanticLibrary|Packages.Semantic|acceptance.(standard_library|semantic_library|group_jsonl)'
python3 tests/Integration/semantic_library.py --bin build/release
python3 tests/Integration/group_jsonl_test.py --bin build/release --extended
```

The [package test](../tests/Integration/standard_library.py) checks all
nine original release digests against the packages from `7898823`. It
then checks that rebuilding the full 18-release index without caching
produces the same bytes. With the [eight direct dependencies](../examples/stdlib/all.json)
the 2.x packages expose 102 implementations with 200 test obligations
and 29 formal contracts. Package tests use recorded provider calls.

The full suites used LLVM and MLIR 22.1.8 on ARM64. The sanitizer builds
enabled both ASan and UBSan.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | ---: |
| macOS | Apple Clang 21 | dev | 425 |
| macOS | Apple Clang 21 | release | 425 |
| macOS | Apple Clang 21 | sanitize | 424 |
| Ubuntu 24.04 | GCC 13.3 | release | 427 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 426 |

Independent ARM64 builds on macOS and Ubuntu produced identical bytes
for all 18 artifacts and index
`a420ff2c78c4f1e519b40a5812aab03c90160ea1c8a4608ae1667a4d5dc4b81b`.
In a migration check the current CLI accepted a 1.x lock made using the
previous CLI and the original `std.encoding` 1.0.0 digest. Updating to
1.1.0 proved 11 affected exports. Attempting to switch the same store to
2.x failed at the changed public descriptor for `std.math.checked_add`.
The original consumer still returned the same sorted values.
With the macOS release executables and application manifest copied outside
the checkout and `PATH` pointing to a nonexistent directory, the CLI built
the same index, installed the packages and selected the stable sorting
implementation using its checked contract.

The [semantic demonstration](../tests/Integration/semantic_library.py)
reports results for a fixed set of requests. The percentages describe
this fixture only.

| Check | Observed outcome |
| --- | --- |
| Discovery and rejection | Four suitable requests resolved out of twelve. All eight intentional rejections were correct. |
| Stability | An independent stable sort checked 750 tagged triples per strategy. Insertion preserved equal-key order in every case. Exchange reordered equal keys in 120 cases. |
| Contract implication | Four determinate results in five cases, including a conditional domain. An empty requested domain stayed unknown. |
| Program construction | Two multi-stage plans and two direct plans. Each generates call wiring and zero new implementation nodes. No LLM is invoked. |
| Composition | The file reader consumes a live grant and replays its recording offline. A separate two-call pure program proves its connection and result. |
| Reuse | After a process restart the pinned reduction reused every required compilation and verification query. Cache-disabled execution reproduced the evidence and objects. |
| Replacement | Updating `std.encoding` from 2.0.0 to 2.1.0 recompiled one function and executed six tests in the direct consumer. Its proof key and object bytes stayed identical. |
| Target selection | The same modular i32 theorem selected different strategies for ARM64 and x86-64. The foreign-target check emitted code only. |
| Negative evidence | The division and minimum challenges both recovered concrete counterexamples after restart without solver checks. An abstract countermodel for `time.after` stayed unknown. |
| Resource selection | The direct big-endian writer saved 50 bytes of graph arena storage. Five interleaved batches per implementation report median elapsed times for 256 inputs, including MCP and worker overhead. |

The script reports end-to-end program exercise time and observed timing
differences for each run. These values depend on host load. Only checked
resource bounds can satisfy mandatory limits. For example, the direct
writer's median batch took 0.13 ms longer on macOS and 0.05 ms less on
Ubuntu in one pair of release runs. The resource selection was based on
arena use. Neither observation establishes a latency advantage.
See the [discovery guide](semantic-library.md)
and [invalidation tests](../tests/Invalidation/SemanticLibrary.cpp).

## Milestones 6.5 and 7

These results describe the original milestone runs. See the
[checked calls and native providers](#checked-calls-and-native-providers)
section for the later runs on both hosts, including both extended workloads.
Both ARM64 hosts used the standalone LLVM and MLIR 22.1.8 packages.
The sanitizer builds enabled ASan and UBSan.

| Host | C++ compiler | Preset | Tests passed |
| --- | --- | --- | --- |
| macOS | Apple Clang 21 | dev | 412 |
| macOS | Apple Clang 21 | release | 412 |
| macOS | Apple Clang 21 | sanitize | 411 |
| Ubuntu 24.04 | GCC 13.3 | release | 414 |
| Ubuntu 24.04 | Clang 22.1.8 | sanitize | 413 |

An additional GCC 13.3 sanitizer run on the Ubuntu VM timed out in two
editor tests under load. In isolation `api.structural_scale` passed in
228 seconds. The `api.semantic_merge` script passed directly in 143
seconds, exceeding CTest's 120-second limit. The identical script on a
clean build of milestone 6 (`c12169f`) also took 143 seconds on that VM.

## Versioned packages

Run `ctest --preset dev -R '^Package|acceptance.packages'`. The
[unit tests](../tests/Unit/PackageTest.cpp) check deterministic
backtracking, version ordering, artifact validation, cross-package
upgrades and rollback. The [integration test](../tests/Integration/packages.py)
creates a temporary local registry, fetches from a loopback server and
checks the CLI, MCP, warm and cache-disabled proofs, historical locks
and archive restoration. It also installs the JSON Lines graph into a
second store, runs it offline, accepts a metadata-only update and checks
that a change outside the equivalence model leaves the previous version
runnable. Two MCP sessions stage a removal and an upgrade from the same
head. Once the upgrade commits with a new caller, the removal fails with
a conflict and remains available only in the losing draft. These tests
need no external registry or credentials.

On ARM64 macOS and Ubuntu 24.04, independently packing the two versions
in the [upgrade walkthrough](../README.md#review-a-dependency-upgrade)
produced byte-identical artifacts and indexes. Both systems resolved
the same lock for an exact 1.0.0 requirement. Ubuntu installed the macOS
artifacts from that lock, upgraded a separate branch to 1.1.0 and ran
the unchanged consumer with result `42`. The main branch retained 1.0.0.

In a separate Ubuntu check, a temporary HTTPS registry served the
1.0.0 release. The release CLI rejected an unknown certificate issuer
and a hostname mismatch before making an HTTP request. With the test CA
trusted only inside a temporary filesystem root and the correct hostname,
the fetch returned a byte-identical index and artifact. After stopping
the registry, an offline install and run of the consumer returned `42`.

## Streaming JSON Lines

Run `python3 tests/Integration/group_jsonl_test.py --bin build/release --extended`.
The [application](../examples/stdlib/group_jsonl.json) calls the packaged
`std.json` and `std.collections` operations. It decodes JSON lines, groups
signed integers by Unicode key, sorts the keys and each group's values, and
emits one line per group. The driver checks every output byte against an
independent implementation and compares cold, warm and fresh runs. It
also checks that a 6 MiB budget fails without publishing a partial result.
The [standalone graph](../examples/group_jsonl.py) is the original baseline.

Both macOS and Ubuntu release runs verified the upgrade of the transitive
`std.encoding` dependency from 2.0.0 to 2.1.0. The equivalence checker
proved all 13 affected exports, including `std.json.ingest_groups`.
Cache-disabled review reproduced the comparisons. Applying the reviewed
update needed no additional equivalence solver checks. The output digest
on both machines was `f9339197f1f9b14ff89c742dda5c44ed8fa083617f43b87e1de8d6cef67edec2`.

On ARM64, macOS dev and release and Ubuntu 24.04 release processed
104,857,600 input bytes (819,200 rows in 50 chunks). All three produced
the same 7,844,608 output bytes in 512 groups and reported 846,913
allocations with 8,640,376 peak live bytes under a 9,437,184 byte
arena budget. The budget covers graph allocations.
Worker overhead, I/O staging and the reference computation are separate.
The default `acceptance.group_jsonl` test uses 4 MiB.

## Memory and scalable collections

The [grouping test](../tests/Integration/group_records_test.py) loads
[five graph functions](../examples/group_records.py) and sends the
dataset as an immutable byte snapshot. The compiled parser builds a
record vector. The next function groups the records in a hash map and
sorts by numeric key. The writer and its decimal helper build a byte
buffer and emit the resulting CSV. Python generates the input and
independently computes the expected output.

```sh
ctest --preset dev -R 'acceptance.group_records|api.memory|^Memory|^Arena'
python3 tests/Integration/group_records_test.py --bin build/release --extended
python3 tests/Verification/memory_differential.py --bin build/release --programs 27 -O2
python3 tests/Verification/memory_differential.py --bin build/release --tables --programs 4 -O2
python3 tests/Verification/memory_differential.py --bin build/dev --programs 27 --no-cache
```

ARM64 release runs on macOS and Ubuntu 24.04 produced identical output
and accounting. Both sizes made three allocations.

| Input bytes | Records | Keys | Output bytes | Budget bytes | Peak live bytes |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 3,724,866 | 360,000 | 2,048 | 33,706 | 9,437,184 | 8,454,240 |
| 16,777,216 | 1,048,576 | 262,144 | 3,034,618 | 25,165,920 | 25,165,920 |

These are reserved arena bytes including descriptors and hash buckets.
The host, input snapshot, output capture and native stack have separate
limits. The extended case fills the input window. Its peak is the sum
of 16 bytes per row, 32 bytes per map entry and two 48-byte descriptors.
At 25,165,919 bytes an `insert` in the grouping function reported
`allocation` with no partial output. A 2 MiB limit on the first input
failed at the parser's `push`.

In a separate zero-budget check, a graph split an immutable input at
`floor(length / 4)` and emitted the two slices in reverse order. The
worker and standalone executable matched a reference rotation for seven
binary inputs from zero through 16 MiB, with zero graph allocations.
Emitting one more byte after the full window returned `output_limit`
without partial output. The indexed proof for every rotated byte was
inconclusive at the default solver limit. It succeeded with
`--solver-rlimit 15000000 --solver-ms 10000` on macOS and
`--solver-rlimit 100000000 --solver-ms 30000` on Linux.

The default test compares cold, warm and cache-disabled runs. Each
execution links in the worker. The warm run compiled zero functions and
the cache-disabled run compiled all five. It also checks MCP upload,
output paging, an independent native executable and a C11 client with a
caller-owned region. The [runtime tests](../tests/Unit/MemoryTest.cpp)
compare 20,000 deterministic table updates and removals against a reference
map and check stale tickets, view relocation and exact accounting. Another
1,200 operations on a map of string keys to vectors of strings check
recursive reclamation, dense order after sorting, lookups and live charges.
The [verification tests](../tests/Verification/Memory.cpp) replay
exported formulas with an independent Z3 context and replay concrete
budget and bounds witnesses in the worker. They also compare evidence
after a budget change with a cache-disabled evaluation.
All 13 distinct maps from a subset of the Boolean domain to Booleans,
including both dense orders, were checked against worker results.
Repeating the proofs on the warm cache performed zero solver checks.

The [allocation model](../tests/Verification/memory_differential.py)
generates two live owners and a sequence of fallible allocations, writes,
bulk appends, clears and reservations. It checks each result, capacity,
length and last element against an independent implementation. Each
contract also checks peak usage and cleanup. Seed 9713 yielded 27 programs
across bytes, strings and vectors. At 17 budgets per program, including
zero and 128 MiB, the worker and solver agreed with all 459 predictions.
The verifier refuted 27 opposite claims with witnesses matching the worker.
The 459 warm repeats ran no solver checks. An unoptimized cache-disabled
run reproduced all verdicts. Seed 7278 under the macOS sanitizers added
204 predictions and 12 refutations.

With `--tables --programs 4 -O2`, the same seed 9713 checks maps and sets
through insertion, replacement, deletion, sorting and lookup. All 68
predictions were proven and all four opposite claims were refuted. The
68 warm repeats needed zero solver checks and `--no-cache` reproduced
every verdict.

On macOS, Z3 4.16.0 and cvc5 1.5.0 independently replayed five
fresh-arena contracts from the same regenerated SMT-LIB manifest.
They covered the minimum of two sorted `i64`, `f32` and `f64` elements,
map lookup after replacement and sorting, and set membership after
removal and sorting. Both solvers found all five domains satisfiable
and all five violation queries unsatisfiable.

With `--programs 96 --seed 41809` the default solver work limit was
insufficient for some sequences of bulk copies. The differential test
sets `--solver-ms 20000 --solver-rlimit 100000000` locally. With that
allowance it proved all 1,632 predictions and refuted 96 opposite claims,
both with `-O2` and with `--no-cache`. The 1,632 warm proofs needed zero
solver checks. The product defaults are unchanged.

For the native ABI check, macOS produced object bundles for ARM64 macOS,
ARM64 Linux and x86-64 Linux. The two ARM64 bundles linked with a C++20
caller and the C11 runtime on their respective targets. Each executable
ran the three-row example ten times using the same 1,024-byte region,
reinitializing it before each run. Each run matched the expected 13
output bytes, reached a peak of 224 bytes and released all storage.
Only the object format was checked for x86-64.
The [C++20 integration test](../tests/Integration/memory.py) also checks
stale tickets, mismatched arenas, disallowed aliases and reserved
descriptor words. It verifies the reported function even when several
functions share the same descriptor type.

On macOS ARM64 all 376 tests passed in each of the development, release
and Clang shared-library builds, and all 375 enabled sanitizer tests
passed. The two official MCP clients exercised the memory effect and
per-call budget. A separate C++20 consumer of a relocated SDK passed
three borrowed rows through `Runner::executeRows` using a 96-byte arena.
After a restart, it ran the same cases without recompiling. On Ubuntu
24.04 ARM64 all 378 release and 377 sanitizer tests passed, including
the two tests for the worker's seccomp filter. Sanitizer runs used
AddressSanitizer and UndefinedBehaviorSanitizer with
`UBSAN_OPTIONS=halt_on_error=1`.

## Equivalence and compositional proofs

The [exhaustive comparison test](../tests/Invalidation/equivalence.py)
generates pairs of programs with three Boolean parameters. It changes a
callee between snapshots, leaves its caller untouched and runs every
input tuple on both snapshots through `graph.execute`. It checks the
return, first guard and any committed bytes. An exact refutation must
select the first differing tuple and reproduce both worker observations.

```sh
python3 tests/Invalidation/equivalence.py --bin build/dev --rounds 64 --seed 7014
python3 examples/equivalence.py --bin build/dev
```

The 64-pair run on ARM64 macOS made 1,024 worker observations. The
checker proved 27 pairs equivalent and refuted 37. A restarted client
reused the comparisons with zero solver checks. Cache-disabled evaluation
agreed on all verdicts, witnesses and keys.

The [contract tests](../tests/Verification/Composition.cpp) replay the
exported SMT formulas in a fresh context. They exercise overlapping and
disjoint cases, uncovered inputs, equal arguments, separate write positions
and proof-index instantiation. The [comparison tests](../tests/Verification/Equivalence.cpp)
check proof reuse across edits to both closures, changes of signedness
in a shared type, large folds, guard order, current expression identities,
byte input and output and unestablished assumptions.
The [CLI and MCP tests](../tests/Integration/equivalence.py) check review
pinning, paging, rollback, extraction, inlining, deletion, external calls,
scoped signature migration, large shared helpers and solver limits.
In a graph with one helper and 255 callers, the gate proved all 256 roots
with one solver check while returning only the last row. Adding another
caller exceeded the limit on the full gate. Explicitly selecting all 256
callers then succeeded using the cached helper proof.

The [official SDK exercise](../tests/Integration/sdk_client.py) on macOS
ARM64 passed with both MCP Python SDK 1.30.0 and 2.3.0. Both clients read
39 tool schemas, staged a scoped refactoring and checked a restricted
claim on the draft. The [installed C++ example](../examples/native/main.cpp)
also compared an alternative on a private fork. A second process loaded
the proof without a solver check.

On macOS ARM64 with LLVM and MLIR 22.1.8 and Z3 4.16.0, all 333 tests
passed in each of the development, release and Clang 22 shared-library
builds. All 332 tests enabled under AddressSanitizer and UndefinedBehaviorSanitizer
passed with `UBSAN_OPTIONS=halt_on_error=1`. The sanitizer configuration
omits the relocated installation test.

## Structural search and refactoring

The [scale test](../tests/Integration/structural_scale.py) creates one
identical multiplication in each of 1,024 distinct callers. After setup
the agent needs five MCP requests to find the group, preview extraction,
begin a transaction, stage the review and commit. The same test with
10,000 callers used 837 request bytes across those five messages on an
ARM64 macOS release build. The preview paged the changed bindings and
affected functions independently. A second worker with caching disabled
verified both boundary callers and ran the middle caller.

```sh
python3 tests/Integration/structural_scale.py --bin build/release --count 10000
```

The [temperature example](../examples/temperature_refactor.py) moved the
shared conversion into a pure helper. Its caller retained the sensor read
and its expression identity. Verification replayed one call and performed
zero live operations.

The [CLI and MCP tests](../tests/Integration/refactor.py) migrate a public
signature, nested calls, test inputs, a property predicate and a pinned
contract together. The reverse migration restores the original public
digest. Failed checks, stale reviews and a failing second step leave the
prior draft intact. Both Python MCP SDK 1.30.0 and 2.3.0 exercised the
restricted structural editing workflow with input schema validation.

The [differential checks](../tests/Invalidation/refactor.py) compare
warm and cache-disabled verification evidence and worker results after
inlining, extraction, replacement, parameter removal and numeric
conversion. They cover ordered external replay, discarded arguments with
observable effects, division guards, nested folds and lexical scope.
With `--rounds 128`, the optimized worker matched the independent Python
evaluator on 768 cases before and after a coordinated parameter reorder,
inlining and removal. The cache-disabled worker agreed on the rewritten
programs. The [authorization tests](../tests/Integration/refactor.py) also
confirm that an assertion dependency stays protected and that a trusted
policy pin can reject a proposed contract migration.

## External calls and replay

The [sensor graph](../examples/sensor.json) ran twice against the same
snapshot with different host readings. Changing the Celsius value from
20 to 10 changed the result from 68 to 50 degrees Fahrenheit without
recompiling. With the readings file removed, replay of the first call
returned 68. Changing the sensor number caused `replay_mismatch` at
`/1/1` in the function body.

The [integration driver](../tests/Integration/capabilities.py) also checks
one unit and one integration test under release policy. Verification
replayed two calls and reproduced both objects. Warm verification ran no
queries. A warm release run issued exactly one live request. The
cache-disabled run replayed the two tests and issued one live request,
returning the same value. A failed policy check issued none. Importing
signed test evidence for the original example into a separate store kept
the results reproducible without transferring a host grant.

A separate check transferred the snapshot and the second recording
from macOS ARM64 to Linux ARM64 and x86-64. Both Linux workers returned
50 with the same snapshot and recording digests. Both denied live access
when launched without grants. In a second transfer the Linux ARM64
sanitizer build accepted six signed macOS cache records. It replayed the
test once for the new target and worker. Warm verification ran no queries
and agreed with a cache-disabled run.

In a 16 MiB stream check, a provider recorded the input size and the
last byte. It returned one `ok` value and one typed `error` value.
After removing the provider, cache-disabled replay reproduced every
output byte. Changing the last input byte caused a mismatch on the
second call and published zero bytes.

The [independent evaluator](../tests/Verification/external.py) generated
128 programs with nested calls, byte I/O, branches and folds. Each of the
four runs (O0, O2, warm O2 and cache-disabled O2) matched 1,024 return
values and byte streams and consumed 9,219 calls in order. The warm run
compiled zero functions. The [worker tests](../tests/Verification/Capabilities.cpp)
check the 256-call boundary and the location of the first excess call.
They also compare warm and fresh results after editing a shared layout
referenced only from a capability declaration.

```sh
ctest --preset release -R 'External\.|Capabilities|WorkerReply|api\.capabilities|runner\.'
python3 tests/Verification/external.py build/release/graphc --seed 851421 --programs 128
UBSAN_OPTIONS=halt_on_error=1 python3 tests/Verification/external.py build/sanitize/graphc --seed 44009 --programs 256
```

The second seed on the macOS ARM64 sanitizer build matched 8,192
results and byte streams across the four runs, covering 74,644
replayed calls. A separate C++ client linked the installed
`GraphC::Runtime` and `GraphC::Wire` targets with both static and shared
libraries. Both clients read 10.0 from the configured provider and replayed
it in a new engine with the same digest. MCP Python SDKs 1.30.0 and
2.3.0 each exercised live calls and replay with only `graph.execute`,
`graph.describe` and `graph.exports` enabled.

| Platform | Release | ASan and UBSan |
| --- | ---: | ---: |
| macOS ARM64 | 298/298 | 297/297 |
| Ubuntu ARM64 | 300/300 | 299/299 |
| Ubuntu x86-64 in QEMU | 300/300 | — |

The macOS development and Clang 22.1.8 shared-library builds each passed
298 tests. All five extended release checks passed on macOS. Both Linux
targets exercised the ordinary and brokered syscall filters. The ARM64
sanitizer run executed `api.semantic_merge` separately after a timeout
during concurrent builds. It passed in 88 seconds with the original
120-second limit. Counts include each test once.

## Dynamic values

The [numeric driver](../tests/Integration/numeric_values.py) compares
worker results against Python integer arithmetic and IEEE rounding. The
default run takes 256 operand pairs per type through O0, O2, warm O2 and
cache-disabled O2. It also checks all 100 combinations of numeric casts.
Each run compares 262,144 result fields across those four modes, including
their JSON types. Integer-to-binary32 expectations use integer arithmetic
to resolve midpoint ties without an intermediate binary64 rounding.

On macOS ARM64, the exhaustive mode tried all 65,536 operand pairs for
each of `i8` and `u8` and kept the usual sample sizes for the other types.
All 14,307,220 field comparisons passed. The driver also checked 1,590
division failures, including every zero divisor for the eight-bit types
and signed minimum divided by negative one. Warm execution required no
new compilation. Cache-disabled execution reused no persistent queries.

```sh
python3 tests/Integration/numeric_values.py --bin build/release --exhaustive
ctest --preset release -R '^api\.(extended_values|values_host)$'
```

The [temperature program](../examples/temperatures.json) ran 66 test cases
and one solver check under critical policy. The contract covers the number
of readings and the exact label including the suffix. Examples and a sampled
property check the numerical conversion. The default three-second solver
timeout was insufficient under x86-64 software emulation. The same proof
passed with `--solver-ms 15000` and the unchanged solver resource limit.
On macOS ARM64, [external replay](../examples/replay.py) regenerated the
same SMT-LIB manifest from scratch for Z3 4.16.0 and cvc5 1.5.0. Both
solvers found a valid input and ruled out a contract violation.

Verification after reopening the store executed no new queries, tests or
solver checks. A second store imported the signed cache and the snapshot
separately. It reused all eight records, then reproduced the same evidence
with its cache disabled. See the [schema 6 upgrade results](upgrade.md#compatibility-checks).

The standalone example has no call edge, so it uses critical policy. In
a separate release check a second function sliced the readings and called
the converter. An integration test exercised a full input vector and a
12-scalar label. An optimized build executed zero new queries, and a
cache-disabled build reproduced both native object files byte for byte.

| Platform | Release | ASan and UBSan |
| --- | ---: | ---: |
| macOS ARM64 | 286/286 | 285/285 |
| Ubuntu ARM64 | 287/287 | 286/286 |
| Ubuntu x86-64 in QEMU | 287/287 | — |

Both Linux targets exercised the worker syscall filter. A clean shared
library build with Clang 22.1.8 on macOS passed all 286 tests. MCP Python
SDKs 1.30.0 and 2.3.0 round-tripped nested strings, `f32` samples and the
maximum `u64` value and accepted a fractional expected result.

## Stable expressions and semantic merge

The [differential driver](../tests/Invalidation/semantic_merge.py) generated
512 functions on macOS ARM64 with the release preset. Each trial made two
sets of disjoint edits, mixing paths and expression IDs. A persistent server
merged the branches in one direction. A cache-disabled server reversed the
direction and edit order. Both produced the same bodies, expression IDs,
per-expression diffs, object digests and verification reports. Worker results
matched the independent Python evaluator on all 3,072 inputs. The warm
compile, verify and execute requests ran zero new queries. The independent
server reused zero persistent queries.

```sh
python3 tests/Invalidation/semantic_merge.py --bin build/release --rounds 512 --seed 926415
python3 examples/semantic_merge.py --bin build/release
```

The [merge tests](../tests/Integration/semantic_merge.py) also cover a
4,093-site body. Two batches of 256 edits produced 512 changed occurrences
and the expected sum. Overlapping batches identified one conflicting
function with the first 100 site diagnostics. A combined body exceeding
the operation budget left the target draft unchanged. The
[identity tests](../tests/Integration/expression_ids.py) check review replay,
restart, extraction, archive transfer, damaged history and repeated merges.
See the [schema 5 migration results](upgrade.md#compatibility-checks).

The release suite passed on macOS ARM64, Ubuntu ARM64 and an x86-64
Ubuntu 6.8.0-155 kernel in QEMU. Both Linux guests used the worker syscall
filter. The host's x86-64 translation layer could not install that filter,
so those worker requests failed closed. The full-system VM needed extra
temporary space for the cache tests. A complete rerun with a 2 GiB scratch
filesystem passed. The Python SDK checks exercised selection, mutation,
extraction preview and diff with MCP 1.30.0 and 2.3.0. ASan and UBSan
checks passed on macOS and Ubuntu ARM64.

## Mixed edits across branches

At `206b323` on macOS ARM64, four [differential runs](../tests/Invalidation/structured.py)
made 560 drafts. Each run created a second branch and alternated edits
against independent heads. Edits switched between concrete descriptors and
references to type and constant nodes, changed shared values and shapes,
altered tests and reverted earlier changes. The compiler rejected the
92 drafts with deliberately unsatisfied obligations. A persistent server
and a separate cache-disabled server produced identical object sets,
release reports and first pages of the violation formulas. Both matched
an independent Python implementation on 15,680 cases.

A second check predicted affected functions directly from each edit. All
1,084 compilation candidates reported by preview matched those predictions.
The ordinary cached build compiled 368 units, all from that set. Counts
exclude release reproduction checks and the cache-disabled pass. The same
sequence on the earlier release build at `01212c9` gave identical counts.

```sh
driver=tests/Invalidation/structured.py
server=build/release/graph-mcp
python3 "$driver" "$server" --rounds 128 --seed 171207
python3 "$driver" "$server" --rounds 128 --seed 171207 --optimized
python3 "$driver" "$server" --rounds 128 --seed 171207 --paged
python3 "$driver" "$server" --rounds 128 --seed 171207 --paged --optimized
```

## Structured programs and shared snapshot pages

The [mixed-edit test](../tests/Invalidation/structured.py) exercised the
compiler at `0dcd1a3` on macOS ARM64. It made 292 drafts, including 48
deliberate test failures. In every draft a four-worker MCP server agreed with
a separate cache-disabled server on the object set, a page of the violation
formula, and the complete release report. Both agreed with a separate
Python implementation on all 8,176 cases. The edits covered enum order,
record layout, array width, input effects and fixtures, wrapped arithmetic,
property seeds, and reverts. The unrelated function and its test stayed
cached. Restoring the initial program needed zero new queries.

```sh
driver=tests/Invalidation/structured.py
server=build/release/graph-mcp
python3 "$driver" "$server" --rounds 64 --seed 12440
python3 "$driver" "$server" --rounds 64 --seed 12441 --optimized
python3 "$driver" "$server" --rounds 64 --seed 12442 --paged
python3 "$driver" "$server" --rounds 64 --seed 12443 --paged --optimized
```

The first attempt was interrupted by host sleep. Workers timed out and no
timed-out verification was accepted. All four runs above were repeated in full
with unchanged limits. CTest runs the smaller paged, optimized case.

## Initial compiler baseline

These runs were made on 16 December 2026. The compiler and solver sources
in `2e20268` are unchanged in `e6d14d6`. The latter also includes the
MCP catalog, cache-signing and command-line fixes described below.
The [demo driver](../examples/demos.py) checks explicit
object comparisons across processes. The
[benchmark report](../benchmarks/RESULTS.md) identifies its own revisions.
Run the [clean build](../README.md#build-from-a-clean-checkout) first.

## End-to-end acceptance

```sh
ctest --preset dev --output-on-failure
python3 examples/demos.py --bin build/dev
```

The driver creates temporary stores, performs the edits and checks actual
query counters. It fails on unexpected recomputation. All six demos also
passed using the installed `e6d14d6` SDK.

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

The [C++ example](../examples/native) built against a separate release
installation. The first run executed five queries including one compilation
and one test. On restart it reused all five and returned 42 with no JIT work.
The installed tools also opened the release and page-count databases created
with `2e20268`. They reused all 14 and 15 records, respectively. Both
object sets matched independent cache-disabled builds.

## Platforms and tools

The machines used upstream LLVM and MLIR 22.1.8. The macOS host was an Apple
M4 Max. Ubuntu x86-64 ran under local emulation. The two Linux ARM64 guests
ran on this same physical Mac. The two GitHub Actions workflows were checked
with `actionlint`. These numbers describe local runs at `e6d14d6`.

| Environment | Build | Compiler | SQLite | Z3 | Passing CTest tests |
| --- | --- | --- | --- | --- | --- |
| macOS 27.0.1 ARM64 | Debug and Release | Apple Clang 21 | 3.54.0 | 4.16.0 | 98 each |
| macOS 27.0.1 ARM64 | Release, shared GraphC libraries | Homebrew Clang 22.1.8 | 3.54.0 | 4.16.0 | 98 |
| Ubuntu 24.04.5 x86-64 | Release | GCC 13.3 | 3.45.1 | 4.8.12 | 98 |
| Ubuntu 24.04.5 ARM64 | Release | GCC 13.3 | 3.45.1 | 4.8.12 | 98 |

Fresh Git archives built using the documented presets on macOS and Ubuntu
x86-64. The macOS source path contained spaces. The normal suite includes
installation, relocation and a separate CMake client. It runs the dialect
fixtures under lit on Ubuntu and directly with FileCheck on macOS.
The ASan and UBSan preset passed 97 tests on each of the three platforms.
It omits the SDK relocation check. A separate macOS
ThreadSanitizer build passed the 21 query and parallel tests five times.

On the Mac, the shared-library build imported all 14 release records
from the static GraphC build made with Apple Clang. A cache-disabled build
matched the object-set digest. Both builds returned identical JSON for the
page-count example, including the counterexample and its evidence.

## MCP client interoperability

The [official SDK exercise](../tests/Integration/sdk_client.py) exposed a
missing `cacheScope` and `ttlMs` in the modern tool catalog. After the fix
at `64a5a1b`, both Python SDK 1.30.0 (2025-11-25) and 2.3.0 (2026-07-28)
accepted all 25 schemas. Both clients passed on macOS ARM64 and
Linux x86-64 at `e6d14d6`. Each caught a rejected commit, repaired the
draft and executed the published function after restarting the server.
The second process validated seven records and ran zero verification queries.
Both signed 64-bit limits survived the round trip, including wrapping
`9223372036854775807 + 1` to `-9223372036854775808`.
See the [SDK commands](agents.md#official-python-sdk).

The [launcher test](../tests/Integration/arguments.py) runs discovery and
malformed commands in an empty directory and checks for unexpected output
files. It also checks that a branch named `--no-cache` cannot silently consume
the cache control flag. Selecting that branch requires the explicit
`--branch=--no-cache` form.

## Sanitizer timing

On the ARM64 Linux VM, two tests reached their 90-second limit in an earlier
unoptimized sanitizer build. The same binaries passed individually in 69 and
147 seconds. A small string-reading example reproduced the slowdown with
address instrumentation. The `sanitize` preset now uses `-O1 -g`. Both tests
passed three more times at that setting with the original deadlines.

## Correctness checks

- [Store tests](../tests/Unit/StoreTest.cpp) exercise immutable revisions,
  metadata, history, rollback, snapshot isolation and recursive components.
  The SCC tests compare invalidation with an independent reachability check.
- [Query tests](../tests/Invalidation/QueryTest.cpp) check historical reuse,
  red-green propagation, negative reads, cycles, deferred payloads and corrupt
  rows. [Parallel tests](../tests/Invalidation/Parallel.cpp) exercise concurrent
  readers, changed heads, wait cycles and deep proof dependencies.
- [Competing MCP processes](../tests/Integration/agents_race.py) race to
  publish on one head. The test also holds a SQLite write reservation
  while another opener switches to WAL mode. After the reservation is
  released, the new connection sees the initial history and the store
  persists WAL mode. [Recovery tests](../tests/Integration/recovery.py)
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

## Reproducible counterexamples

```sh
python3 examples/capacity.py --bin build/release
```

Both original tests passed the proposed page-count edit. The proof rejected
it. Before `2e20268`, the same solver version and verification key on Linux
x86-64 and ARM64 yielded different valid witnesses. Reusing the key for two
different outputs would conflict with the cache's determinism check.

The [witness selection rule](rfcs/0006-contracts.md#reproducible-counterexamples)
now yields `9223372036854771713` on the Mac and all three Linux installations.
The worker replayed the incorrect answer of `-2251799813685248`. The repaired
answer is `2251799813685248`. The new regression test and 56 boundary pairs
passed. Only the leaf proof ran after repair. The original caller's proof key
remained current.

All four installations returned identical evidence and repaired graph
digests. The verification keys agreed on Linux. The Mac used a different
solver version, so its verification key differed.

| Content | BLAKE3 digest |
| --- | --- |
| Refutation evidence | `20b16e08c223f8f2564905bad8ab2e68e656ab4340dd1d2eba4e0d9bf8811122` |
| Repaired snapshot | `be39e28ebce805fd251a4819584323900570b3b3d67582a32562569a7dd0c7b0` |

The [finite-set oracle](../tests/Verification/witnesses.py) independently
orders the failing tuples for generated contracts with zero to eight arguments.
The first request, a process restart and a cache-disabled run agreed for all
432 checks. The Mac and Linux x86-64 also returned identical evidence digests
for every check, including tuples with common prefixes several hundred bits
long. The script emits one JSON line per seed for comparison.

```sh
for seed in 71 1 11 1337 418 553 32 19 4747 61789 100003 892220; do
  python3 tests/Verification/witnesses.py build/release/graph-mcp --seed "$seed"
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

### Signing a committed snapshot

The [native signing tests](../tests/Unit/CacheTest.cpp) caught two cases
that the CLI's snapshot selector had already excluded. A C++ caller could
sign a preview. It could also pass a foreign snapshot with a matching number
and a different digest. Both cases now fail before creating any cache files.
A pinned historical snapshot still signs successfully.

At `96f1cb9`, the two independently booted ARM64 guests repeated the handoff
with the additional signing check. A Linux x86-64 producer also generated a
bundle for the ARM64 consumer. The table shows first-import counts for both
directions. The macOS consumer checked each producer separately. Every
consumer executed `twice(40)` to 42 and matched the object set for its own
target in the table above. The ARM64 pair used separate virtual machines.
The x86-64 pair used separate builds and stores in the same Linux guest.

| Producer | Consumer | Reused | Executed |
| --- | --- | ---: | ---: |
| Linux ARM64 | Linux ARM64 | 14 | 0 |
| Linux x86-64 | Linux x86-64, prior CLI at `d6bf1f8` | 14 | 0 |
| Linux ARM64 | Linux x86-64 | 6 | 8 |
| Linux x86-64 | Linux ARM64 | 6 | 8 |
| Linux ARM64 | macOS ARM64 | 4 | 10 |
| Linux x86-64 | macOS ARM64 | 4 | 10 |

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

Comparing `7cc27b7` and `2e20268` in both directions exercised a verifier-only
change. Only the two contract checks ran. Reuse covered the other 12 records,
including tests and reproducibility checks. The matching option for this
comparison is `--expect-reused type_check mlir llvm_ir compile run_test reproduce`.
The installed `e6d14d6` SDK repeated the comparison with `7cc27b7` in
both directions and gave the same 12 hits. The shared and static
`e6d14d6` builds reused all 14 records.
