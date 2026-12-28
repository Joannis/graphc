# GraphC

**Change software with evidence, not guesswork.**

Let agents make small changes while you review what changed and see what still
works. GraphC keeps functions, types, tests and contracts together in a persistent
program graph, so verification is part of the edit, not an afterthought.

**Built by agents, for agents.** The feedback loop is simple:

1. An agent inspects the graph and proposes a typed edit.
2. GraphC previews the semantic change and returns a review digest.
3. The agent stages that review and runs the applicable tests and proof obligations.
4. Failed checks and available counterexamples guide the next edit.
5. The agent commits under the chosen verification policy when its checks pass.
   You can review the change and its evidence rather than trust the agent's account.

A passed contract establishes the property it specifies, not every behavior a
person might have intended. Unsupported or unresolved proofs are not proof of
correctness. See the [agent workflow](docs/agents.md) for the concrete API.

GraphC is experimental C++20 compiler infrastructure built on LLVM and MLIR.
A local SQLite store holds immutable program revisions and the evidence behind
reusable work. You can interact through a CLI or connect your coding tools over
MCP. GraphC stores program and verification data locally.

[Try it](#try-it) · [Build](#build-from-a-clean-checkout) ·
[Work with MCP](#use-graphc-with-mcp) ·
[Application examples](docs/construction.md) · [Language reference](docs/language-and-verification.md)

## What you can do

- **Change a function without losing its identity.** Review the semantic diff,
  [refactor a graph](#refactor-a-graph), or
  [merge two edits to one function](#merge-two-edits-to-one-function).
- **See what still checks out.** Attach tests and contracts directly to program
  identities, inspect failed obligations, and
  [prove a rewrite preserves behavior](#prove-a-rewrite-preserves-behavior)
  where the proof is supported. GraphC tracks which results can be reused.
- **Find gaps in your tests.** Verification and commits run bounded
  [mutation checks](docs/agents.md#find-gaps-in-a-test-suite) by default and
  suggest regression tests for review. Opt out with `--no-mutation-testing`.
- **Turn a checked program into software you can run.** Build native executables
  and libraries, build a [standalone HTTP server](#build-a-standalone-http-server),
  or explore supported WebAssembly and device targets.

The [completion tracker](#verify-and-reload-a-completion-tracker) is an example of
what this looks like in practice: one graph, checked behavior under retries and
power loss, and a live code change. See the [validation record](docs/validation.md)
for test coverage and the [benchmark results](benchmarks/RESULTS.md) for measured
incremental work.

GraphC builds the **0.2.0 development version**. Store and semantic formats are
still evolving. Opening an older store upgrades it to schema 7;
[back up the store first](docs/upgrade.md). GraphC is distributed under the
[MIT License](LICENSE). Third-party dependencies retain their own licenses.

The CLI and MCP exchange JSON. For example, this function body computes an
increment once and uses the result twice:

```json
["let", ["add", ["arg", 0], 1], ["mul", ["local", 0], ["local", 0]]]
```

With argument `4`, it returns `25`. Both `local` expressions read the same
immutable value by scope depth. The graph needs no variable name or source file.
See [local values](docs/rfcs/0015-local-values-and-folds.md) for the exact semantics.

## Try it

After [building GraphC](#build-from-a-clean-checkout), run this from the repository
root. [`examples/release.json`](examples/release.json) declares two functions,
two tests and two contracts. It builds a function that increments its input twice.

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/program.sqlite" --policy release < examples/release.json
build/dev/graphc run "$work/program.sqlite" --entry twice -- 40
build/dev/graphc build "$work/program.sqlite" --entry twice --policy release --exe "$work/twice"
"$work/twice" 40
```

The isolated run reports `"result":42`; the native executable prints `42`.
The release policy checks the attached obligations before building. The native
executable runs under the caller's privileges, so use `graphc run` to evaluate
untrusted graph edits. See [the first-program guide](#build-your-first-native-program)
for embedding, protected interfaces and release evidence.

## Explore further

| If you want to… | Start here |
| --- | --- |
| Explore a graph and review drafts locally | [GraphC Studio](studio/README.md) |
| Integrate a coding agent | [MCP guide](#use-graphc-with-mcp), [agent API](docs/agents.md) |
| Learn the language and standard library | [Language and verification](docs/language-and-verification.md), [stdlib](docs/stdlib.md) |
| Build a checked application | [Construction guide](docs/construction.md), [examples below](#start-a-source-application) |
| Run a kernel on Adreno, CUDA, ROCm or QNN | [Accelerator setup and examples](docs/rfcs/0167-vendor-accelerators.md#build-and-run) |
| Understand correctness checks | [Proof of a rewrite](#prove-a-rewrite-preserves-behavior), [completion tracker](#verify-and-reload-a-completion-tracker) |
| Inspect the implementation | [Architecture](docs/architecture.md), [invariants](docs/invariants.md), [scope](#scope) |
| See evidence behind performance and coverage claims | [Validation record](docs/validation.md), [incremental benchmarks](benchmarks/RESULTS.md) |
| Propose a change | [Contributing](CONTRIBUTING.md) |

`graphc version` reports the pinned compiler, runtime libraries, supported targets,
semantic format and compatibility versions.

## Build from a clean checkout

Use CMake 3.25+, Ninja, Python 3.10+ for graph generation and tests, SQLite 3.37+, libsodium, Z3
with C++ headers (tested with 4.8.12 and 4.16.0) and the **22.1.8**
LLVM and MLIR development packages with shared libraries and the X86, AArch64 and
WebAssembly backends. Install `wasm-ld` before configuring to enable [browser builds](docs/rfcs/0088-browser.md).
The build uses
LLVM's BLAKE3 implementation. CMake prefers a system GoogleTest 1.14+ and otherwise
downloads a SHA-256 pinned GoogleTest 1.17.0 archive at configure time. Install
GoogleTest first for an offline build.

On an Apple Silicon Mac with Xcode command line tools and Homebrew, install
[llvm@22](https://formulae.brew.sh/formula/llvm@22) and the other dependencies.

```sh
brew install cmake ninja llvm@22 googletest z3 libsodium
```

Use the pinned Homebrew Clang compiler on macOS, as CI does. AppleClang 17
(Xcode 16.4) produces crashing Release binaries when copying nested GraphC values;
configuration rejects that compiler. Select one
[macOS SDK](https://cmake.org/cmake/help/latest/variable/CMAKE_OSX_SYSROOT.html)
before configuring a fresh build directory. This keeps the compiler and
CMake's SQLite header search on the same SDK.

```sh
export SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"
toolchain="$(brew --prefix llvm@22)/bin"
export CC="$toolchain/clang" CXX="$toolchain/clang++" OBJCXX="$toolchain/clang++"
```

On Ubuntu 24.04 x86-64, the following script adds the signed
[LLVM Noble repository](https://apt.llvm.org/) and installs the development packages.
Read the script before using it on a shared machine.

```sh
sudo bash cmake/install-noble.sh
```

Build and run the test suite from the repository root, using the macOS compiler
environment above on macOS. If the build directory was previously configured with
a different compiler, use a fresh build directory.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
build/dev/graphc version
build/dev/graphc --help
build/dev/graphc verify --help
```

The CLI returns JSON for both help commands. Use `graphc tools [graph.METHOD]`
for the input schemas exposed to agents. Use `graph-mcp --help` for the
stdio server's launch options and supported protocol versions.

The `release` preset enables optimization. The `sanitize` preset uses AddressSanitizer
and UndefinedBehaviorSanitizer with debug information, frame pointers and
[`-O1`](https://clang.llvm.org/docs/AddressSanitizer.html#usage).
It keeps debug assertions enabled.
Use `-DCMAKE_PREFIX_PATH=/prefix` at configure time for a custom installation.
Tests require LLVM [FileCheck](https://llvm.org/docs/CommandGuide/FileCheck.html)
and Python's SQLite module with SQLite 3.37+. When the toolchain supplies
[lit](https://llvm.org/docs/CommandGuide/lit.html), CTest uses it to run the dialect
fixtures. Otherwise a Python driver runs the same inputs and FileCheck assertions.

## Use GraphC with MCP

Put the development build on your shell path from the repository root.
GraphC exposes the local `graph-mcp` stdio server to MCP clients. Register it
once in [Codex](https://learn.chatgpt.com/docs/extend/mcp?surface=cli); no database
or package arguments are needed.

```sh
export PATH="$PWD/build/dev:$PATH"
codex mcp add graphc -- "$(command -v graph-mcp)"
```

In a trusted project, run `graphc init` once for the verified standard
library. Start the client in that directory or a subdirectory. To check
the resolved paths without opening the database, run `graph-mcp --show-project`.
For an empty graph, skip initialization. The first graph tool call creates
`.graphc/graph.sqlite` on demand.

In Codex, start a new session in the project and check `/mcp` for `graphc`.
Try “Use the graphc MCP server to call graph.describe with topic stdlib.
Show me how to find capabilities without using the shell.” See
[Codex project instructions](docs/agents.md#codex) to make MCP the default
for GraphC work.

Other clients that support MCP over stdio can launch `graph-mcp` directly.
See the [agent API](docs/agents.md#mcp-stdio) for project discovery, tools and
transport details. Keep using the CLI for setup and linking standalone executables.

The CLI can also create a project with `graphc init path/to/app`. Keep
`.graphc/graphc.lock` and `.graphc/.gitignore` to restore the same packages
on another machine. Application changes live in the local database. Use
snapshot export to transfer those changes. See [discovery and explicit
overrides](docs/agents.md#project-discovery).

## Start a source application

From an empty directory, with `graphc` on your path, create and check a
service using the bundled HTTP and TCP packages.

```sh
graphc init --template service --name demo.hello --checked
graphc install
graphc obligations --locked
graphc test --locked
graphc build --locked
graphc run --locked
graphc run --locked -- --listen 127.0.0.1:8080
```

Inspect `semantic_obligations` for the checked entry, its policy and
any outstanding obligations. The first run returns a bind action in
the isolated worker. The second starts a separate executable.
Try `curl http://127.0.0.1:8080/` in
another shell and stop the server with Ctrl-C. Use `--template command`
for an application that initially returns 42.

Edit `graph.json` and `tests.json`. Commit them with `package.json`,
`graphc.app.json`, any `contracts.json` and `graphc.lock`. Keep
`.graphc/` local. To add dependencies from a trusted local workspace,
set `GRAPHC_PACKAGES` to the absolute `sources.json` path returned by
`graphc package build` or pass `--packages FILE` to `graphc add`.
For example, `graphc add web db.sqlite http.client` extends the lock
without changing existing releases. Use `graphc install --locked` to
restore the exact solution on another machine with those sources.
Adding a dependency never grants live I/O.

See the [agent workflow](docs/agents.md#build-an-application) and
[application format](docs/rfcs/0065-application-projects.md) for
imports, pinned native links and review before installation.

Use [checked application contracts](docs/agents.md#check-application-obligations)
to catch unhandled errors, unjoined tasks, invalid protocol transitions,
unsafe retries, classified data flows, unit mismatches and budget overruns.

### Reproduce a native application build

From a project with a committed `graphc.lock`, run:

```sh
graphc build --reproducible
```

The result includes the executable path in `binary` and the path to a portable
JSON receipt in `build_receipt`. Keep that receipt with your release artifacts.
On a clean checkout with the same target, options, toolchain, SDK and any
operator-approved native bindings, rebuild against the original receipt:

```sh
graphc build --verify-build /path/to/build-receipt.json
```

Both commands require the lockfile and bypass the query cache. A verified
rebuild reports `reproduction_verified: true` only when the sources, object
digests, link inputs recorded in the receipt and final executable SHA-256
match. Use the same policy and adapter options on both runners. The receipt
assumes a pinned host environment for system libraries and runtime
dependencies. See [native build receipts](docs/rfcs/0169-reproducible-native-builds.md).

### Run a parallel command

In another empty directory, try a checked task group with two independent
producers and a join. It has no package or adapter dependencies.

```sh
graphc init --template tasks
graphc install
graphc test --locked --policy critical
graphc run --locked
graphc run --locked --standalone -- --task-stats
```

Both executions return 42. The worker reports three starts including
the join. The standalone command prints its task counts to stderr.
Edit `workers` in `graph.json` to change the concurrency limit. The
[task group guide](docs/agents.md#run-a-task-group) covers typed
channels, deadlines and cancellation on a failed Result.

Rally is GraphPkg's two-player table tennis scoreboard. Try the
[standalone margin example](examples/rally_margin) without setting up
the server. It takes two query results, checks the scores concurrently
and proves that a successful difference is in the range −999 to 999. Its
[proof](docs/rfcs/0079-guarantee-projections.md) depends on which
scores are valid and their values. Changing the validator's error
number preserves the margin proof once GraphC reestablishes those
properties. The [validation record](docs/validation.md) shows which
compilations, tests and solver checks ran after the edit.

## Build your first native program

The following graph defines two functions, two tests and two contracts. The
entry `twice` calls `increment` twice. Start in the repository root.

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/program.sqlite" --policy release < examples/release.json
build/dev/graphc run "$work/program.sqlite" --entry twice -- 40
build/dev/graphc build "$work/program.sqlite" --entry twice --policy release --exe "$work/twice"
"$work/twice" 40
```

The last command prints `42`. The executable needs only the host system runtime.
You can move it away from the build tree and database. Linking requires the
system C compiler at `/usr/bin/cc` and creates a new file. Use `graphc run`
for isolated evaluation of untrusted graph edits. A standalone executable runs
with its caller's privileges.

Use `--root UUID` for stable entry selection across renames. On graphs without
protected exports, `--entry` matches a display name and implicit selection
chooses a unique `main` or the sole function.
For embedding, use `build --library NEW_DIR` for a static library or
`build --out NEW_DIR` for individual object files. Both include a manifest,
typed `graphc.h` calls and an optional C failure handler. See
[native applications and C callers](docs/rfcs/0014-native-applications.md).

### Let GraphC assign the IDs

To create the same program in a separate store with fresh logical IDs,
use [batch-local names](docs/rfcs/0034-batch-references.md). A function
may declare `"id":"$inc"` and its test can refer to `"subject":"$inc"`.
The response includes the assigned UUIDs in `refs`. In a persistent session,
an agent can [preview and stage](docs/rfcs/0035-staging-a-review.md) this
batch without sending it twice.

```sh
build/dev/graphc apply "$work/named.sqlite" --policy release < examples/references.json
build/dev/graphc run "$work/named.sqlite" --entry twice -- 40
```

The next section uses the original `program.sqlite` with its fixed IDs.

### Protect a public interface

For a release, bind public names to UUIDs, signatures, effects and reviewed
contract revisions. As the trusted specification editor, add the following
module to the example above. Ordinary agents can then edit implementations
without redirecting the program through a metadata rename.

```sh
build/dev/graphc apply "$work/program.sqlite" --allow-spec-changes --policy release < examples/release-api.json
build/dev/graphc call "$work/program.sqlite" graph.exports
build/dev/graphc run "$work/program.sqlite" --policy release -- 40
```

The default is now `twice`. Use `--expect-interface DIGEST` with the reported
`public_interface` to reject a missing or changed interface. The generated
header provides `graphc_export_inc` and `graphc_export_twice` aliases.
See [protected public exports](docs/rfcs/0024-public-exports.md).

### Require reviewed evidence in CI

The [policy file](examples/release-policy.json) for the example above
requires contracts on both functions, a unit test on `increment`, an
integration test on `twice` and reproducible objects. It also pins the
reviewed interface and four exact test and contract revisions.

```sh
policy=examples/release-policy.json
build/dev/graphc verify "$work/program.sqlite" --policy-file "$policy"
build/dev/graphc call "$work/program.sqlite" graph.requirements --policy-file "$policy"
build/dev/graphc build "$work/program.sqlite" --policy-file "$policy" --out "$work/reviewed"
```

Start `graph-mcp --db DB --policy-file FILE` to enforce the same checks
at commit. The operator controls the file. See the [format, trust boundary
and coverage rules](docs/rfcs/0027-evidence-policies.md).

Use an [editable promise](docs/rfcs/0166-editable-promises.md) to record a
Boolean decision, prove it against GraphC code, and send a committed failing
revision to Qwen Fleet.

### Link the program into a C or C++ application

Using the store with the protected exports and policy above, build a
[static library](docs/rfcs/0037-static-libraries.md) and link a C11 client.

```sh
pkg="$work/package"
build/dev/graphc build "$work/program.sqlite" --policy-file "$policy" --library "$pkg"
cc -std=c11 -I"$pkg" examples/twice.c "$pkg/graphc_guards.c" "$pkg/libgraphc.a" -o "$work/client"
"$work/client"
```

[The client](examples/twice.c) prints `42`. It needs no LLVM, database or
GraphC installation at runtime. For C++ compile the guard file as C, or
provide a non-returning `graphc_fail` matching the generated header. Only
link trusted code into your application.

Generated wrappers pass inline composite arguments by value. Initialize the
whole struct before setting its active fields (`T value = {0}` in C or
`T value{}` in C++). For a [bounded vector or string](docs/rfcs/0043-dynamic-values.md),
set `length` and fill that many `items`. A string item is a Unicode scalar
stored as `uint32_t`. Keep the default IEEE floating-point environment
for calls, including any code reached through other graph functions.

For [owned collections](docs/rfcs/0047-owned-collections.md#native-applications),
compile the package's `graphc_memory.c` as C11 too. Supply a memory region
to `graphc_init`. The generated wrappers pass descriptors and check their
arena, bounds and aliases. Release returned owners with `graphc_release`.

### Call the program from Swift

On a Mac, add `--bind swift` to generate a SwiftPM package next to the library.

```sh
app="$work/app"
build/dev/graphc build "$work/program.sqlite" --policy-file "$policy" \
  --library "$work/bound" --bind swift
mkdir -p "$app/Sources/App"
cat > "$app/Package.swift" <<'SWIFT'
// swift-tools-version: 5.9
import PackageDescription
let package = Package(
  name: "App", platforms: [.macOS(.v14)],
  dependencies: [.package(path: "../bound/swift/GraphCProgram")],
  targets: [.executableTarget(name: "App", dependencies: ["GraphCProgram"])])
SWIFT
cat > "$app/Sources/App/main.swift" <<'SWIFT'
import GraphCProgram
print(GraphC.twice(40))
SWIFT
swift run --package-path "$app"
```

This prints `42`. Each public export becomes a static function on `GraphC`.
Records become structs, enums and variants become enums, and a graph Result
becomes a `Swift.Result`. Name your shared types to get readable Swift names.
Linking an archive built for another interface fails.

The generated code is not covered by the graph's tests or proofs. A guard failure
still ends the process, so return expected errors as Results. Owned maps, sets
and nested collections are rejected with the name of the export. See
[the type mapping, ownership rules and how to combine archives for several Apple
platforms](docs/rfcs/0151-language-bindings.md).

## Build a data processing application through MCP

[The telemetry example](docs/telemetry.md) creates a parser, a four-channel
aggregator, tests and formal obligations through the stdio agent interface.
Export a standalone program and run it with an alert threshold of 10.

```sh
work=$(mktemp -d)
python3 examples/telemetry.py --bin build/dev --db "$work/telemetry.sqlite"
build/dev/graphc build "$work/telemetry.sqlite" -O2 --policy release --exe "$work/report"
"$work/report" 10 < examples/readings.csv
```

Continue with a second agent that finds the alert comparison, extracts a typed
helper on a new branch and proves its threshold rule. The original branch stays
available for comparison.

```sh
python3 examples/refactor.py --bin build/dev --db "$work/telemetry.sqlite"
build/dev/graphc run "$work/telemetry.sqlite" -O2 --branch alerts --stdin -- 10 < examples/readings.csv
```

## Render an HTML template

Use `["emit_text","<h1>Hello 🌍</h1>"]` to append static UTF-8 to a
writer's output. A template needs only the `output` effect. It can exceed
the 64 inline slots. The expression returns the byte count as `i64`.

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/html.sqlite" --allow-spec-changes --policy tested < examples/html.json
build/dev/graphc run "$work/html.sqlite" --policy tested --stdout -- true
```

The [status page](examples/html.json) chooses a message based on its
Boolean argument. Its two unit tests check the complete pages. The
contract checks the output length, return value and distinguishing byte
of the status mark. See [static text and output](docs/agents.md#input-and-output-bytes).

## Build a standalone HTTP server

The [authoring example](examples/web_server.py) uses MCP to discover
library implementations, stage a reviewed graph and verify six handler
tests. The resulting executable serves the page itself. It runs without
Python, GraphC tools, a database or a package directory.

```sh
bin="$PWD/build/dev"
app=$(mktemp -d)
"$bin/graphc" init "$app"
python3 examples/web_server.py --bin "$bin" --project "$app"
(cd "$app" && "$bin/graphc" build --service --policy tested --exe server)
"$app/server" --listen 127.0.0.1:8080
```

Wait for the `listening` event. In another terminal, try the HTML page,
the number of previous successful sends and both echo routes. The page
returns the optional request ID as a header. GET on `/echo` decodes the
query as one URI component. POST echoes the binary body.

```sh
curl -i -H 'X-Request-ID: first' http://127.0.0.1:8080/
curl -i http://127.0.0.1:8080/count
curl -i 'http://127.0.0.1:8080/echo?hello%20world'
curl -i --data-binary 'hello' http://127.0.0.1:8080/echo
```

Press Ctrl-C to stop. Use `--listen 127.0.0.1:0` for an OS-assigned
port or `--max-connections 4` for a finite run. A service requires an
explicit listen address. Only launch trusted builds. This example closes
after each response and limits the
decoded body to 64 KiB. It uses a [subset of HTTP/1.1](docs/rfcs/0058-http.md)
without TLS. See [authoring a service](docs/agents.md#author-a-service)
for the handler interface, state, deadlines and shutdown.

To terminate TLS at a listener, link a [package transport](docs/rfcs/0061-service-transports.md)
with `--service --native FILE`. It negotiates each connection before the
graph sees `accepted`. The handler continues to process plaintext.
Transport code, certificates and database paths stay outside the graph.

Use `--concurrency 256` to serve overlapping connections with a shared
counter. One graph step at a time updates the counter while other sockets
can make progress. For independent sessions, `--state-scope peer --workers 4`
allows four parallel steps with private state. The default is one connection.
The [scheduler](docs/rfcs/0059-service-scheduling.md) bounds admission,
pending bytes and time spent draining during shutdown.

Run the [loopback exercise](examples/service_load.py) on the linked server
to open 1,000 connections, check every echo and report the server's peak
open sockets, worker slots and retained payload bytes.

```sh
python3 examples/service_load.py "$app/server"
```

## Build a binary filter

The [Base64 agent](examples/base64_filter.py) creates three functions, ten
tests and three contracts. A [loop invariant](docs/rfcs/0026-loop-invariants.md)
establishes output size and safety across up to 4,194,304 iterations.
A [proof index](docs/rfcs/0033-proof-index.md) checks the byte mapping
and padding of every output group.
This example uses both byte capabilities. The
worker's `--stdout` mode and the standalone program write the encoded
bytes without a trailing newline.

```sh
work=$(mktemp -d)
python3 examples/base64_filter.py --bin build/dev --db "$work/filter.sqlite"
printf GraphC | build/dev/graphc run "$work/filter.sqlite" -O2 --stdin --stdout
build/dev/graphc build "$work/filter.sqlite" -O2 --solver-ms 60000 --solver-rlimit 30000000 --policy release --exe "$work/encode"
"$work/encode" < examples/readings.csv
```

The first filter invocation emits `R3JhcGhD`. The encoder accepts up to
12 MiB. Read [how the contracts and byte tests fit together](docs/base64.md).

To chain the encoder and an Adler-32 checksum through MCP, use the
[pipeline example](examples/pipeline.py). It uploads input in chunks and
passes the entire encoded output to the next worker by digest. Run it twice
on one store to see compilation and verification reuse with different data.

```sh
work=$(mktemp -d)
printf GraphC | python3 examples/pipeline.py --bin build/dev --db "$work/pipeline.sqlite"
python3 examples/pipeline.py --bin build/dev --db "$work/pipeline.sqlite" < examples/readings.csv
```

See [session input and output limits](docs/rfcs/0029-session-input.md).
Use [graph.fixture](docs/rfcs/0030-fixtures.md) to turn an upload into a
repeatable test. Test nodes pin the exact bytes by digest and can share one
input or expected output across processes. Saved fixtures can travel in
graph archives and signed caches in cleartext.

## Reuse a library in a second application

[The component example](docs/rfcs/0025-components.md) exports the encoder's
group writer, helper and obligations. A second graph imports that library,
reuses compatible signed results and adds line wrapping. Both programs
are constructed through MCP. The trusted operator handles file transfer.

```sh
work=$(mktemp -d)
python3 examples/components.py --bin build/dev --work "$work/demo"
db="$work/demo/consumer.sqlite"
build/dev/graphc call "$db" graph.exports
build/dev/graphc build "$db" --policy release -O2 --solver-ms 60000 --solver-rlimit 30000000 --exe "$work/wrapped"
"$work/wrapped" < examples/readings.csv
```

The example keeps the two stores, archive and local signed cache under
`$work/demo`. Its ephemeral signing key is discarded. For your own graphs,
preview membership with `graph.component`, then use `--module UUID` with
`snapshot export` and `cache export` at the same pinned commit. Use
`snapshot import DB FILE --compose --allow-spec-changes --expect DIGEST`
as a trusted editor to stage and verify an additive import into an existing
store. UUID conflicts stop the import.

## Develop local packages

Start a workspace, verify a local dependency and build a catalog. Run
the commands below from the GraphC checkout. Each scaffold has a typed
function, a unit test, a formal contract and an export map.
Use `graphc version` to check `flow_format`, `workspace_format`,
`adapter_format` and `buffered_native_abi` before writing source files.

```sh
cli="$PWD/build/dev/graphc"
workspace=$(mktemp -d)
cd "$workspace"
"$cli" package init demo.base
"$cli" package init demo.web
"$cli" package add demo.base@^0.1.0 --to demo.web
# Review the dependency change, then repeat the command with its digest.
"$cli" package add demo.base@^0.1.0 --to demo.web --if-review DIGEST
"$cli" package test demo.web
"$cli" package preview --verbose
"$cli" package build --locked
"$cli" package audit
cd -
```

`add` and `upgrade` preview by default. Applying a reviewed edit writes
the exact `graphc.workspace.lock` and local catalog. After editing a
source file, use `package build` without `--locked` to select its new
development revision. Keep the sources and lock in version control.
`package test --no-cache` rechecks from scratch. Use the same operations
through [MCP](docs/agents.md#develop-workspace-packages). See the
[workspace format](docs/rfcs/0064-package-workspaces.md) for native
adapter declarations, trust boundaries and incremental verification.

## Install a versioned graph package

The [math manifest](examples/packages/math.json) selects one export
module. Pack it from a verified graph and create a local index. The
[consumer manifest](examples/packages/app.json) accepts compatible
releases in the 1.x line. Here the producer and consumer share a trusted
local directory.

```sh
work=$(mktemp -d)
cli=build/dev/graphc
lib="$work/math.sqlite"
app="$work/app.sqlite"
"$cli" apply "$lib" < examples/release.json
"$cli" apply "$lib" --allow-spec-changes < examples/release-api.json
"$cli" package pack "$lib" --manifest examples/packages/math.json --store "$work/packages"
"$cli" package index "$work/packages" --config "$work/sources.json"
"$cli" package resolve --packages "$work/sources.json" \
  --manifest examples/packages/app.json --out "$work/graphc.lock"
"$cli" package install "$app" --packages "$work/sources.json" \
  --locked "$work/graphc.lock" --allow-spec-changes
"$cli" call "$app" graph.packages
"$cli" apply "$app" < examples/packages/caller.json
"$cli" run "$app" --root 90000000-0000-4000-8000-000000000001 -- 40
```

The [consumer](examples/packages/caller.json) calls the exported `twice`
function by UUID. The worker returns `42`. Library names and default
entries stay scoped to the package. The installed snapshot is self-contained.

For a remote source, obtain a reviewed index digest independently and
run `graphc package fetch HTTPS_BASE --index DIGEST --store DIR --config NEW_FILE`.
Only the fetch command contacts a registry. Pass `--packages FILE` to
`graph-mcp` to use the same local catalog. See `graph.describe` topic
`packages` and the [source trust model](docs/rfcs/0049-versioned-packages.md).

### Review a dependency upgrade

Continue in the same shell. Version 1.1.0 [rewrites the increment
function](examples/packages/increment-rewrite.json) from `x + 1` to
`x - (-1)`. The original lock still selects 1.0.0. Previewing an update
checks the full application and compares both `inc` and its caller
`twice` with their previous implementations.

```sh
"$cli" apply "$lib" < examples/packages/increment-rewrite.json
"$cli" package pack "$lib" --manifest examples/packages/math-1.1.0.json --store "$work/packages"
"$cli" package index "$work/packages" --config "$work/next.json"
"$cli" package update "$app" --packages "$work/next.json" --allow-spec-changes --preview
```

Inspect `changes`, `verification` and `compatibility.comparisons`. Both
comparisons should be `proven`. To accept the reviewed plan, substitute
the returned `review` digest for `DIGEST`. A stale review or an
inconclusive proof leaves the application on its last committed version.

```sh
"$cli" package update "$app" --packages "$work/next.json" --allow-spec-changes --if-review DIGEST
"$cli" package lock "$app" --out "$work/updated.lock"
```

The graph and its dependency pins advance in a single commit. Keep the
exported portable lock in version control to reproduce that selection.

## Compile a checksum tool

The [Adler-32 graph](examples/adler32.json) takes a read-only snapshot of
standard input. Build a standalone command or evaluate it in the bounded worker.

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/checksum.sqlite" --policy critical < examples/adler32.json
printf Wikipedia | build/dev/graphc run "$work/checksum.sqlite" --stdin
build/dev/graphc build "$work/checksum.sqlite" -O2 --exe "$work/adler32"
printf Wikipedia | "$work/adler32"
"$work/adler32" < README.md
```

The checksum of `Wikipedia` is `300286872`. The contract proves input safety
and bounds on the two result words. The tests compare the computed checksum
with known values. The [input effect](docs/rfcs/0017-input-snapshots.md)
supports arbitrary bytes up to 16 MiB per invocation. For larger inputs use
[streaming](#group-a-json-lines-stream-by-string-key). MCP takes explicit data
in a tool call. It has no graph operation for opening a local file.

The [CRC-32 example](examples/crc32.py) creates two functions and a
[typed graph constant](docs/rfcs/0032-typed-constants.md) through MCP.
Its helper contract checks all 32-bit words against four independent
bit transitions. The entry contract checks safety and result bounds.

```sh
work=$(mktemp -d)
python3 examples/crc32.py --bin build/dev --db "$work/crc.sqlite"
build/dev/graphc build "$work/crc.sqlite" -O2 --exe "$work/crc32" --policy release --solver-ms 20000
printf 123456789 | "$work/crc32"
```

The program prints `3421780262`. Change a table value with specification
access and `graph.preview` will show which readers and evidence may change.

## Work with structured input

The [reading example](examples/reading.json) returns a measurement or an explicit
error. Its contract checks every index and every combination of three records.

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/reading.sqlite" --policy critical < examples/reading.json
build/dev/graphc build "$work/reading.sqlite" --exe "$work/read"
sensors='[{"enabled":true,"value":42},{"enabled":false,"value":4},{"enabled":true,"value":9}]'
"$work/read" "$sensors" 0
"$work/read" "$sensors" 1
"$work/read" "$sensors" -1
```

The commands print `{"ok":42}`, `{"error":"disabled"}` and `{"error":"missing"}`.
Use `graphc run "$work/reading.sqlite" -- "$sensors" 0` for an isolated call.
[Structural values](docs/rfcs/0016-structural-values.md) describes fixed arrays,
records, enums, explicit results and their C and C++ representations.

The [point example](examples/points.json) defines a record once and
uses its [shared layout](docs/rfcs/0036-shared-layouts.md) in both function
signatures and a literal. The result is `{"x":42,"y":11}`. Use
[`graphc.type/2`](docs/rfcs/0039-composite-layouts.md) to embed that same
point in other records, arrays, vectors or results. `graph.query` can return both
the stored `layout` and its `resolved_layout` in the selected snapshot.

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/points.sqlite" --policy release < examples/points.json
build/dev/graphc run "$work/points.sqlite" --entry shift -- '{"x":40,"y":12}'
```

The [segment example](examples/segments.json) composes two points into a
segment, stores one as a [typed constant](docs/rfcs/0040-constant-layouts.md)
and exports `norm_squared`. Both its functions have postconditions. This
example creates a protected public entry, so it needs specification access.
The call returns 225. The arithmetic wraps at 64 bits.

```sh
work=$(mktemp -d)
db="$work/segments.sqlite"
build/dev/graphc apply "$db" --allow-spec-changes --policy release -O2 < examples/segments.json
build/dev/graphc run "$db" --policy release -O2 -- '{"x":9,"y":12}'
build/dev/graphc build "$db" --policy release -O2 --exe "$work/norm"
```

## Compile and execute a graph

Use a fresh database. These commands start three separate processes.

```sh
work=$(mktemp -d)
build/dev/graphc demo "$work/program.sqlite" --object "$work/first.o"
build/dev/graphc demo "$work/program.sqlite" --object "$work/second.o"
cmp "$work/first.o" "$work/second.o"
build/dev/graphc demo "$work/program.sqlite" --no-cache
```

The example creates a typed function, doubles 21 when positive and returns 42. The first
process compiles one object. The next reports `compilation_executions: 0`, four
validated query results and one JIT link. The four stages are type checking,
MLIR materialization, LLVM IR lowering and native code generation.
The last process bypasses query caches. The CLI will only create new object files.
`graph-opt --lower-to-llvm` and `graph-opt --emit-llvm` read MLIR from stdin.

## Verify attached tests

The demo also creates a unit test and a formal obligation that the result is even.
In the same shell run

```sh
build/dev/graphc verify "$work/program.sqlite" --policy tested --verbose
build/dev/graphc verify "$work/program.sqlite" --policy critical
```

The second process should report zero compilation, test and verification executions,
with cache validations reported separately. Use `--no-cache` to recompute. Verification
exits 0 on success, 2 on unmet policy and 1 on a command error. See the
[evidence and policy model](docs/rfcs/0005-evidence.md) and
[contract proof scope](docs/rfcs/0006-contracts.md).

## Convert a variable number of readings

The [temperature example](examples/temperatures.json) takes a Unicode
label and up to eight signed 16-bit readings in quarter degrees. It builds
the label with `concat` and uses `fold`, `cast` and `append` to return a
vector of `f32` temperatures. The second call exercises the empty vector.

```sh
work=$(mktemp -d)
db="$work/temperatures.sqlite"
build/dev/graphc apply "$db" --policy critical --solver-ms 15000 < examples/temperatures.json
build/dev/graphc run "$db" --entry temperatures -- '"København"' '[-9,0,83]'
build/dev/graphc run "$db" --entry temperatures -- '"🌡"' '[]'
```

The first result is `{"label":"København °C","values":[-2.25,0.0,20.75]}`.
The contract proves that the number of readings stays the same and that
the output label is the original label followed by ` °C`. Two examples and
64 sampled inputs check the conversion to degrees.

For `{"vector":"i16","capacity":8}` the active length is 0–8. The type
reserves nine frame words including the length. `{"string":12}` holds up
to 12 Unicode scalar values. The [operation and encoding rules](docs/rfcs/0043-dynamic-values.md)
cover indexing, slicing, conversion, capacity failures and C interoperability.

## Group and sort records within a memory budget

The [grouping example](examples/group_records.py) generates five GraphC
functions. The compiled graph reads unsigned decimal `key,value` rows,
grows a vector of records, accumulates counts and sums in a hash map,
sorts by numeric key and writes `key,count,sum` rows to a byte buffer.
Each input field takes one to nine digits. End each row with LF.

```sh
work=$(mktemp -d)
db="$work/groups.sqlite"
python3 examples/group_records.py | build/dev/graphc apply "$db"
printf '9,5\n2,1\n9,7\n' |
  build/dev/graphc run "$db" --entry report -O2 --stdin --stdout --memory-bytes 9437184
```

The output is

```text
2,1,1
9,2,12
```

Omit `--stdout` to inspect the JSON result, output preview and `memory`
report. The 9 MiB budget covers live collection storage, including spare
capacity and indexing. The input snapshot, output capture, native stack
and compiler have separate limits. Run the
[multi-megabyte acceptance test](tests/Integration/group_records_test.py)
with `ctest --preset dev -R acceptance.group_records`. The larger
`python3 tests/Integration/group_records_test.py --bin build/release --extended`
case fills the 16 MiB input window and tests a budget one byte below the
required amount.

Declare `"memory"` in the function's effects for
[owned allocations and borrowing](docs/rfcs/0047-owned-collections.md).
`{"vector":"i64"}`, `"string"`, `"bytes"`, `{"map":["i64","u64"]}`
and `{"set":"u32"}` can grow at runtime. Use `borrow` and `slice` for
zero-copy reads, `mut` for exclusive writes and `move` for ownership
transfer. Owners are released at scope exit. `try_alloc`, `try_reserve`,
`try_push`, `try_extend` and `try_insert` let a graph recover when the
region fills.

## Use the standard library

New projects use the checked 3.x releases. [Handle a Result](docs/agents.md#handle-fallible-graphc-calls)
with `try` or `match`, return it intact, or guard a projection with `is_ok`.
An unchecked call fails at type checking. For example, a division by zero
produces `{"error":"division_by_zero"}` and zero divided by three produces
`{"ok":0}`. Older lock files keep their selected releases.

The [eleven standard packages](docs/stdlib.md) provide collection algorithms,
Unicode strings, binary codecs, JSON, arithmetic and statistics, I/O, time,
test helpers, TCP actions, HTTP messages and [resource lifetime policies](docs/stdlib.md#resource-lifetimes). Each package ships as ordinary
graph functions, tests and a versioned export module. The installed CLI builds a verified local
catalog offline. It needs the matching worker, with no Python dependency
at run time.

```sh
cli=build/dev/graphc
"$cli" stdlib list std.encoding
work=$(mktemp -d)
"$cli" stdlib build "$work/catalog" --config "$work/sources.json" --jobs 3
"$cli" package install "$work/app.sqlite" --allow-spec-changes --policy tested \
  --packages "$work/sources.json" --manifest examples/stdlib/report.json
"$cli" package status "$work/app.sqlite"
```

Declare direct dependencies in the manifest and call their public UUIDs.
Use `graphc package lock` to save the selected releases. See
[package resolution](docs/rfcs/0049-versioned-packages.md) and
[library verification](docs/rfcs/0050-standard-library.md).

Agents can [discover and compose capabilities](docs/semantic-library.md)
without knowing package or function names. Use `stdlib.find` to search
by typed laws and bounds, `stdlib.compose` to plan an executable graph
and `stdlib.specialize` to pin a target or replay a selection. The
[demonstrations](tests/Integration/semantic_library.py) exercise contract
implication, resource limits, counterexample reuse and cross-compilation.
The [interval example](examples/stdlib/interval.py) selects three generic
operations by their typed contracts. GraphC [reuses their proofs](docs/semantic-library.md#instantiate-a-generic-operation)
and checks the result for both orderings of the input limits.

Use `request.recovery` to [generate error handling and cleanup](docs/semantic-library.md#generate-error-handling-and-cleanup)
for a Result-valued composition. The [Rally query](examples/rally_query.py)
composes a checked single-row query with connection cleanup and
preserves the first error if cleanup also fails. Its live mode requires
an approved local adapter. Replay uses recorded calls.

## Group a JSON Lines stream by string key

[This application](examples/stdlib/group_jsonl.json) calls `std.json` and
`std.collections` to group integers by string key, sort the keys and each
vector, and emit one line per key. All processing runs in the isolated worker.

```sh
work=$(mktemp -d)
db="$work/jsonl.sqlite"
cli=build/dev/graphc
"$cli" stdlib build "$work/catalog" --config "$work/sources.json"
"$cli" package install "$db" --allow-spec-changes --policy tested \
  --packages "$work/sources.json" --manifest examples/stdlib/report.json
"$cli" apply "$db" --allow-spec-changes --policy tested < examples/stdlib/group_jsonl.json
printf '%s\n' '{"key":"δ","value":7}' '{"key":"δ","value":-2}' |
  build/dev/graphc run "$db" -O2 --entry group_jsonl --stdin --stream --lines \
    --memory-bytes 9437184 --stdout -- '[]'
```

The result is `{"key":"δ","values":[-2,7]}`. Each object has exactly two
fields, `"key"` and `"value"`, in either order. Whitespace between tokens
is optional. Keys accept JSON escapes and UTF-8. Values are decimal
integers in the full signed 64-bit range. A record must fit in one chunk
and a serialized group in one 16 MiB output page.

For statistics and a preview, omit `--stdout`. The 9 MiB budget covers
the graph arena. Input and output windows, temporary output storage and the
worker's own memory are separate. See [nested ownership, streaming and
proof limits](docs/rfcs/0048-nested-storage.md). The full 100 MiB
differential test checks the same application before and after a proven
`std.encoding` upgrade. The [standalone generator](examples/group_jsonl.py)
remains available for stores without packages.

```sh
python3 tests/Integration/group_jsonl_test.py --bin build/release --extended
```

## Call a host service and replay its result

[The sensor graph](examples/sensor.json) requests `sensors.temperature`
with a `u32` sensor number and a `f64` result. The host chooses how to read
the sensor. This [example provider](examples/sensor_provider.py) looks up
the number in a local file of Celsius readings. The graph converts the
temperature to Fahrenheit.

```sh
work=$(mktemp -d)
db="$work/sensor.sqlite"
build/dev/graphc apply "$db" --allow-spec-changes < examples/sensor.json
printf '{"42":20.0}\n' > "$work/readings.json"
python3 examples/sensor_provider.py --grant "$work/readings.json" > "$work/grants.json"
build/dev/graphc run "$db" --capabilities "$work/grants.json" --record "$work/first.json" -- 42
printf '{"42":10.0}\n' > "$work/readings.json"
build/dev/graphc run "$db" --capabilities "$work/grants.json" -- 42
build/dev/graphc run "$db" --replay "$work/first.json" -- 42
```

The two live runs return `68.0` and `50.0`. Replay returns `68.0` without
starting the provider. The attached test uses a recording even during
`apply`, which needs specification access to create the public export.
Running the graph without grants or a recording fails with `capability_denied`.

**Only load grants you trust.** A grant names a host executable with fixed
arguments, a typed interface, a call budget and a timeout. It gives the
graph permission to request real I/O. A provider write may persist even if
a later call fails. See [external calls](docs/rfcs/0044-external-calls.md)
for the protocol, trust assumptions and limits. Process providers require
the execution worker. GraphC cannot formally prove external behavior.

## Link a native package

The [SQLite example](examples/native_sqlite/build.py) builds a local
versioned GraphC package, installs it from an exact lock and links a
standalone command against system SQLite 3. It needs a C compiler and
SQLite development headers. These commands create everything in a
temporary directory.

```sh
work=$(mktemp -d)
python3 examples/native_sqlite/build.py --bin build/dev "$work/sql"
"$work/sql/lookup" --grant sqlite.open --grant sqlite.put --grant sqlite.get --grant sqlite.close 42
```

The command opens a private in-memory database, writes and reads an
integer, closes the database and prints `{"ok":42}`. A [resource link](docs/rfcs/0068-resource-lifetimes.md)
checks the `using` scope. The graph attempts to close on a failed write
or a missing row as well. A failed close prevents the command from
reporting success. The [checked wrappers](examples/native_sqlite/README.md)
return a typed error for a missing row, statement failure or failed close.
A stored zero returns `{"ok":0}`. Try removing a grant to
see `capability_denied`. Inspect `links.json` for operator choices and
`resolution.json` for the resulting pins. To relink the same graph,
provide the reviewed link file again.

```sh
build/dev/graphc build "$work/sql/app.sqlite" --policy tested \
  --native "$work/sql/links.json" --exe "$work/sql/another"
```

Add `--service` for a TCP handler that calls a native package.
Use `graphc.native-links/2` for a package transport or a library that
requires named launch paths. Supply one `--option NAME /absolute/path`
for every declared label. See `graph.describe` topic `native` for templates.

**Review every adapter before linking.** The [package](examples/native_sqlite/package.json)
declares types, effects, ownership, targets and assumptions. The operator
selects the [trusted C object](examples/native_sqlite/adapter.c) by SHA-256
and chooses the system libraries. A linked adapter runs with the program's
OS permissions. Tests use typed recordings, so they do not establish the
live library's behavior. Handles last for one command or service step.
See [agent discovery](docs/semantic-library.md#compose-a-native-package)
and the [binding ABI](docs/rfcs/0060-native-package-bindings.md).

## Scope

Functions support wrapping signed and unsigned 8-, 16-, 32- and 64-bit
integers, finite `f32` and `f64` arithmetic, Booleans, comparisons, lazy
conditionals, assertions, calls, [local values, bounded iteration and bit operations](docs/rfcs/0015-local-values-and-folds.md).
[Structural types](docs/rfcs/0016-structural-values.md) include arrays, records,
enumerations, results and [algebraic variants](docs/rfcs/0082-variants.md).
Use [callbacks](docs/rfcs/0084-callbacks.md) for higher-order operations
and [semantic templates](docs/rfcs/0085-semantic-templates.md) for checked
instantiation. Choose a [declared capacity](docs/rfcs/0043-dynamic-values.md)
for short inline sequences or [owned storage](docs/rfcs/0047-owned-collections.md)
for runtime-sized collections. A function can declare [input](docs/rfcs/0017-input-snapshots.md)
and [output](docs/rfcs/0023-output.md) byte capabilities and
[typed external operations](docs/rfcs/0044-external-calls.md). A worker failure or
counterexample can identify the [exact expression](docs/rfcs/0022-guard-sites.md).
Editing a helper that [controls an assertion](docs/rfcs/0041-assertion-helpers.md)
requires specification access. A preview or diff flags the helper with
`assertion_dependency`.
Try [population count](examples/popcount.json) with `graphc apply` and
`graphc run DB -- -1`. See [semantics and worker limits](docs/rfcs/0004-executable-semantics.md).
Run the CLI alongside its matching `graph-runner`. Use a trusted local store.
The worker runs in a separate process with resource limits. Linux x86-64 and
AArch64 builds default to a mandatory post-link syscall filter. macOS uses
process isolation without that filter. Check `worker_isolation` with `graphc version`.
See [filter requirements and scope](docs/rfcs/0020-worker-filter.md), including
the explicit build option for emulators lacking seccomp.

See [architecture](docs/architecture.md), [invariants](docs/invariants.md)
and [development instructions](AGENTS.md).

## Author a program through the API

To try the built-in example without a fixture file, discover the schema and pipe
the example batch to the commit gate on an empty store.

```sh
work=$(mktemp -d)
build/dev/graphc tools graph.describe
echo '{"topic":"example"}' | build/dev/graphc call :memory: graph.describe | \
  build/dev/graphc apply "$work/example.sqlite" --policy critical
```

Use `graphc preview DB < changes.json` before applying a batch to see which
compilation units and cached checks it can affect. To bind the next apply
to the reviewed changes, pass the returned `review` as `if_review` in the
request. The [batch review example](docs/rfcs/0031-batch-review.md)
shows both processes.

The following commands use an editable JSON fixture and a separate store.

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/program.sqlite" --policy critical < examples/increment.json
build/dev/graphc call "$work/program.sqlite" graph.search --args '{"kind":"function"}'
echo '{"id":"10000000-0000-4000-8000-000000000001","args":[41]}' | \
  build/dev/graphc call "$work/program.sqlite" graph.execute
python3 examples/demos.py --bin build/dev
```

[Agent interface](docs/agents.md) covers the native session API, structured CLI,
MCP stdio and transaction permissions. Start the server with
`build/dev/graph-mcp --db /path/to/graph.sqlite`. The six demos use temporary
stores and real subprocesses. [Demo F](examples/agent.py) discovers a function, previews an edit and
a test together, repairs a failed verification and publishes the change
through MCP. Run `python3 examples/agent.py --bin build/dev --structured-only --selected-tools`
to try the same edits with a [smaller catalog](docs/rfcs/0038-selected-tools.md).

## Refactor a graph

The [temperature example](examples/temperature_refactor.py) finds the same
conversion in a sensor reader and an ordinary calculation. It extracts one
pure helper, leaves the external call in the sensor reader and verifies
both functions using the original tests. No live provider is needed.

```sh
python3 examples/temperature_refactor.py --bin build/dev
build/dev/graphc tools graph.find
build/dev/graphc tools graph.refactor
```

Use `graph.find` for typed patterns, duplicate subtrees, transitive callers,
capability use, unused parameters and unreachable functions. Send one or
more `steps` to `graph.refactor` to extract a helper, inline calls, migrate
a signature, replace expressions or remove unused declarations. It previews
and verifies by default. Review affected functions, contracts, tests, exports
and compilation units before staging. See the [CLI and MCP walkthrough](docs/agents.md#refactor-a-graph)
and [design and safety rules](docs/rfcs/0045-structural-refactoring.md).

## Prove a rewrite preserves behavior

The [equivalence example](examples/equivalence.py) tries to replace
`(x * 2) / 2` with `x`. An existing test passes. GraphC finds a difference
at `x = 4611686018427387904`, where doubling wraps to the most negative
signed 64-bit value. The example replays both results in the worker and
proves that a pair of shifts preserves the original behavior for every
input, including the overflow case.

```sh
python3 examples/equivalence.py --bin build/dev
build/dev/graphc tools graph.equivalence
```

Use `graph.equivalence` to compare functions or revisions. Set
`"equivalence": true` in a `graph.refactor` plan to require a proof for
each affected existing function and caller before staging. Only `proven`
passes the gate. The verifier compares successful returns and output
bytes, and the first guard reason on failure. Two equivalent functions
can both fail. Contracts can additionally require safe evaluation and
combine multiple proved guarantees for the same callee. For nested owners
and mutable collections, [storage congruence](docs/rfcs/0050-standard-library.md#storage-congruence)
can carry full-domain proofs through matching storage operations.
See the [comparison guide](docs/agents.md#compare-functions-and-revisions)
and [proof scope and limits](docs/rfcs/0046-equivalence.md).

## Merge two edits to one function

Run the [two-session example](examples/semantic_merge.py) in a temporary store.

```sh
python3 examples/semantic_merge.py --bin build/dev
```

One editor changes the factor in `score(x) = x * 2 + 1` to 4. A second
editor doubles the whole expression. The factor moves from `/1/2` to
`/1/1/2` and keeps its `expression_id`. The example inspects the merged
draft, publishes it with a test and reads `score(5) = 42` from the other
session.

Use `graph.expressions` to get the ID and current revision, `graph.merge`
to stage compatible edits and `graph.diff` with the function UUID to review
the result. Overlapping edits leave the target draft intact. See the
[agent workflow](docs/agents.md#merge-edits-to-the-same-function) and
[identity and merge rules](docs/rfcs/0042-expression-identities.md).

## Turn a solver counterexample into a test

The [capacity example](examples/capacity.py) builds two functions through MCP.
One rounds a byte count up to 4 KiB pages. The other checks a page budget.
The example proposes the common rewrite `(n + 4095) / 4096` for positive inputs.
Both existing tests pass, but the addition wraps near the signed 64-bit limit.

```sh
work=$(mktemp -d)
python3 examples/capacity.py --bin build/dev --db "$work/capacity.sqlite"
build/dev/graphc verify "$work/capacity.sqlite" --policy critical --verbose
```

Z3 finds a concrete failing input. The example replays it in the native worker
and attaches it as a regression test. The failed edit stays unpublished. A
quotient-and-remainder rewrite satisfies the same rounding contract, so the
budget proof is reusable. The example checks the corrected program against
Python integer arithmetic on 56 boundary pairs after restarting the server.
The optional `--db` argument keeps the graph and its history for inspection.

## Train a model and change its learning rate

[Fit a line](examples/fit.py) to two points. GraphC specializes a typed
loss function, differentiates it in reverse mode and runs gradient descent
with the weights as live state. The rate changes after the first pass.
The final weights are `[2, 1]`. See [the walkthrough](docs/language-and-verification.md#fit-a-line)
to replay the same updates on Metal, WebAssembly and WebGPU.

```sh
python3 examples/fit.py --bin build/dev
```

## Verify and reload a completion tracker

Two jobs report completion with bits 1 and 2. Reports can arrive out of
order, repeat or be lost. The [example](examples/completion.py) creates
the graph over MCP, challenges a weak contract and reproduces two bugs in
discarded drafts. It checks the fixed program against explicit models,
validates its LLVM IR, and updates a running instance between the two
reports. Expect `live_states` to be `[0, 1, 1, 3]`. State 1 survives the
code change.

```sh
work=$(mktemp -d)
python3 examples/completion.py --bin build/dev --output "$work/tracker"
```

The example keeps the SQLite graph, `policy.json` and `exact.json`. It invokes
`graph-proof` with the theorem digest from the reviewed snapshot. That
certificate covers the merge contract. Separate results cover temporal
progress, delivery, durability and translation. See the
[workflow and assumptions](docs/language-and-verification.md#completion-tracker)
for the fault model, browser export and offline checks.

## Replay contract checks outside GraphC

Export a [portable SMT-LIB bundle](docs/rfcs/0021-smt-replay.md) from a
committed graph. The optional replay script uses the `z3` executable on
`PATH` and regenerates the formulas with caching disabled.

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/program.sqlite" --policy release < examples/release.json
build/dev/graphc smt "$work/program.sqlite" "$work/checks"
python3 examples/replay.py --bin build/dev --db "$work/program.sqlite"
```

To use a second solver, run the replay script in a virtual environment with
`cvc5==1.5.0` installed and add `--solver cvc5`. For each contract in dependency
order, require a satisfiable domain and an unsatisfiable violation query.
Replaying the translation does not write verification evidence. Both paths
trust GraphC's symbolic semantics.

## Transfer a program and reuse trusted work

On a dedicated producer, put the program and signed cache in a new transfer directory.
The private signing key stays outside that directory. The producer and consumer can
have independent SQLite stores and source checkouts.

```sh
work=$(mktemp -d)
mkdir "$work/transfer"
build/dev/graphc apply "$work/program.sqlite" --policy release < examples/release.json > "$work/applied.json"
commit=$(python3 -c 'import json,sys; print(json.load(sys.stdin)["committed"])' < "$work/applied.json")
build/dev/graphc snapshot export "$work/program.sqlite" "$work/transfer/program.gcs" --snapshot "$commit"
build/dev/graphc cache keygen "$work/producer.gckey"
build/dev/graphc cache export "$work/program.sqlite" "$work/transfer/cas" \
  --sign "$work/producer.gckey" --snapshot "$commit" --policy release
```

The commands pin one local commit so further edits cannot change which program
gets signed. Cache export checks the selected policy from existing evidence only.
If evidence is missing, run `graphc verify DB --snapshot N --policy release` before
export. The consumer independently enforces its selected policy.

Transfer only the `transfer` directory or mount it read-only on the consumer. Set
`TRANSFER` to that directory. Supply the public `WORKER` pin, `MANIFEST` and `ARCHIVE`
digests from the trusted producer outputs through an independent trusted channel.

```sh
dest=$(mktemp -d)
build/dev/graphc cache import "$dest/new.sqlite" "$TRANSFER/cas" "$MANIFEST" --trust "$WORKER"
build/dev/graphc snapshot import "$dest/new.sqlite" "$TRANSFER/program.gcs" --expect "$ARCHIVE" --policy release
build/dev/graphc build "$dest/new.sqlite" --policy release --out "$dest/objects"
```

Omit the cache import for independent local verification in a fresh store.
A snapshot contains semantic data and metadata. It grants no trust to a producer.
See [snapshot files](docs/rfcs/0011-portable-snapshot.md) and
[trusted workers and revocation](docs/rfcs/0008-cache-exchange.md). Only trust
workers authorized to supply native code and evidence. The
[manual CI handoff](.github/workflows/handoff.yml) uses separate Linux and macOS
runners and transfers only synthetic graph examples and signed caches.

### Reuse node tests across CI runners

For a source project, start a trusted producer with a fresh store. The
[tasks example](#run-a-parallel-command) works in an empty directory.
`install` commits the snapshot needed for export. `test` alone leaves the
source changes uncommitted.

```sh
graphc init --template tasks
graphc install --policy critical
work=$(mktemp -d)
graphc cache keygen "$work/worker.gckey"
graphc cache export .graphc/graph.sqlite "$work/tests" --sign "$work/worker.gckey" --policy critical --tests-only
```

Transfer only `$work/tests` as the cache. Keep the private key out of the
artifact and discard it after signing. On another compatible runner, check
out the sources and lockfile with no local store. Set `TESTS` to the restored
directory and get `WORKER` and `MANIFEST` from the **trusted producer outputs**
independently of the downloaded files.

```sh
mkdir -p .graphc
graphc cache import .graphc/graph.sqlite "$TESTS" "$MANIFEST" --trust "$WORKER" --tests-only
graphc test --locked --policy critical
graphc test --locked --policy critical --no-cache
```

Compare `stats.test_reused` and `stats.test_executions`. The last command
reruns all tests as a control. Only passing deterministic test observations
can travel this way. GraphC checks their inputs and dependency traces again.
Proof obligations and native builds still run locally. If evidence is absent,
incompatible or rejected, run from a fresh store. Never sign an imported store.

[GraphC CI](.github/workflows/ci.yml) applies this to the public Linux release
example. It checks the last five successful `main` pushes for a compatible
artifact using GitHub's authenticated workflow metadata. On a miss or a
changed example, `main` publishes fresh evidence for seven days. Pull requests
can reuse unchanged tests across edits. The compiler test suites still run
in full.

## Measure incremental work

Use `--jobs 4` with `graphc verify`, `graphc build`, `graphc call`, `graphc apply`, `graphc session`
or `graph-mcp` to allow four parallel workers. One worker is the default.
See the [measured results](benchmarks/RESULTS.md) and [benchmark commands](benchmarks/README.md)
for graph shapes, counters, cache-disabled comparisons, parallel scaling and MCP
token measurements.

## Resolve release evidence and export native objects

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/program.sqlite" --policy release --jobs 4 < examples/release.json
build/dev/graphc verify "$work/program.sqlite" --policy release --verbose
build/dev/graphc build "$work/program.sqlite" --policy release --out "$work/objects"
```

The example checks two contracts, one unit test, one integration test and independent
object reproduction for both functions. The warm commands validate cached evidence.
`build` also accepts `--branch NAME`, `--root UUID`, `-O2`, `--jobs N` and `--no-cache`.
Omit all output modes to populate the local cache only. Omit both policy options to compile without
resolving test and proof obligations. The output contains relocatable objects and
`manifest.jsonl`. See [the policy and object format](docs/rfcs/0009-release.md).

## Cross-compile the same graph

These commands use the release example above. Each run emits two relocatable
objects, a C header, a failure handler and a manifest for the selected target.

```sh
build/dev/graphc version
for triple in x86_64-pc-linux-gnu aarch64-unknown-linux-gnu arm64-apple-macosx14.0.0 \
  arm64-apple-ios17.0.0 arm64-apple-ios17.0.0-simulator
do
  build/dev/graphc build "$work/program.sqlite" --target "$triple" -O2 --out "$work/$triple"
done
```

Changing the target preserves type checks and semantic MLIR. The LLVM IR and
objects have separate cache entries. You can also use `--library` for any
of these targets. Link with the destination C toolchain. For iOS, compile
the package's C sources and your application with the matching Xcode SDK.

```sh
sim=arm64-apple-ios17.0.0-simulator
build/dev/graphc build "$work/program.sqlite" --target "$sim" -O2 --library "$work/ios-sim"
xcrun --sdk iphonesimulator clang -target "$sim" -std=c11 -I"$work/ios-sim" \
  client.c "$work/ios-sim/graphc_guards.c" "$work/ios-sim/libgraphc.a" -o "$work/client"
xcrun simctl spawn booted "$work/client"
```

Use `arm64-apple-ios17.0.0` and the `iphoneos` SDK for devices.
`--exe` and worker execution require a matching platform. An uncached foreign
test remains unsupported until a matching worker checks it. See
[cross-compilation and target evidence](docs/rfcs/0028-cross-targets.md)
for the signed handoff and consumer verification procedure.

## Embed GraphC in a C++ application

Install into a private directory and build [the standalone example](examples/native).
The installed CMake package resolves the same LLVM, MLIR, Z3, libsodium and SQLite
development dependencies as the compiler build. Use a compatible compiler and C++
standard library. Run the application twice to observe cross-process reuse.

```sh
work=$(mktemp -d)
cmake --install build/dev --prefix "$work/sdk"
cmake -S examples/native -B "$work/app" -G Ninja -DCMAKE_PREFIX_PATH="$work/sdk"
cmake --build "$work/app"
"$work/app/increment" "$work/program.sqlite"
"$work/app/increment" "$work/program.sqlite"
```

Link `GraphC::API` for the whole authoring and verification stack or a smaller
component such as `GraphC::Graph` for storage alone. The example uses the trusted
native transaction API. It calls `graphc::EquivalenceChecker` on a private fork
and reports the proof separately from the worker result. On the second run
`proof_stats.solver_checks` is zero. Use `graphc::Session` at an agent boundary to enforce
publication policy. The exported `GraphC::runner` target locates the worker when
configuring the consumer. Reconfigure that application if you move the SDK.

### Install only the proof checker

To check [portable certificates](docs/rfcs/0098-certificates.md) on another
machine, install the `Certificates` component from a built tree. Obtain
the theorem digest from a reviewed graph independently of the proof file.

```sh
work=$(mktemp -d)
cmake --install build/dev --component Certificates --prefix "$work/checker"
"$work/checker/bin/graph-proof" proof.json --expect "$TRUSTED_THEOREM_DIGEST"
```

A C++20 consumer can use the same installation with
`-DCMAKE_PREFIX_PATH="$work/checker"`. Its CMake project needs LLVM
22.1.8, SQLite and threads. It can leave out the verifier, Z3, MLIR,
libsodium and the worker.

```cmake
find_package(GraphC 0.2 CONFIG REQUIRED COMPONENTS Certificates)
target_link_libraries(my_checker PRIVATE GraphC::Certificates GraphC::Wire)
```

Use [the CLI source](tools/graph-proof/main.cpp) for an example of bounded
file input, independent pin checking and error handling.

## Run deterministic property and fuzz tests

```sh
work=$(mktemp -d)
build/dev/graphc apply "$work/sample.sqlite" --jobs 2 < examples/sampled.json
build/dev/graphc verify "$work/sample.sqlite" --verbose
```

The example checks 320 generated invocations in two worker processes. The second
command validates both records without executing any test cases. The
[generator and evidence format](docs/rfcs/0010-sampled-tests.md) cover reproducible
boundary inputs, explicit seeds and counterexample replay.
