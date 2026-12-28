# GraphC benchmarks

See [measured results](RESULTS.md) for the hardware, revision IDs and workload limits.
See the [compact MCP fixture](compact_mcp/README.md) for scripted edits with fresh verification.

Build the release preset with tests enabled, or set `GRAPHC_BUILD_BENCHMARKS=ON`.
Each size, topology and worker count uses a fresh process, a temporary SQLite
file and deterministic logical IDs. The full pipeline run compiles every function
several times, including independent recomputation. Allow several GiB of temporary
storage and enough time for native code generation on the larger graphs.

```sh
python3 benchmarks/run.py --sizes 100 1000 10000 100000 --jobs 4 > build/matrix.jsonl
for trial in 1 2 3 4 5; do
  python3 benchmarks/run.py --sizes 1000 --jobs 1 2 4 8 16 --shapes chain
done > build/scaling.jsonl
python3 benchmarks/run.py --mode graph --sizes 1000000 --jobs 1 > build/million.jsonl
python3 benchmarks/summarize.py build/matrix.jsonl
python3 benchmarks/summarize.py --scaling build/scaling.jsonl
python3 benchmarks/summarize.py build/million.jsonl
```

### Named discovery

```sh
python3 benchmarks/discovery.py --bin build/release --nodes 1000000 > build/discovery.jsonl
```

The seeder gives each chain function the display name `bench.fn.INDEX`.
For a side-by-side comparison, pass `--reference /path/to/old/bin`
pointing to the previous compatible `graphc` binary directory. The script
compares complete default search responses on the same store. It checks
exact-name and UUID-only results, repeats discovery over MCP, pages
through the last matches and tests draft isolation during a rename.
Each CLI measurement spans a new process. Peak resident memory uses the
child's `wait4` data. MCP times cover one round trip in an initialized
stdio session. No program compilation or tests run in this trial.

### Binary fixtures

```sh
python3 benchmarks/fixtures.py --bin build/release > build/fixtures.jsonl
```

Upload four deterministic 16 MiB binary inputs to the Adler-32 program via
MCP. Each becomes a persistent fixture and a unit test with an independent
Python zlib expectation. For each of three trials start new processes to
verify the graph, list all eight observations and export a signed batch into
a fresh temporary directory. Finish by comparing every verification result
with cache disabled. Use `--count`, `--bytes` and `--trials` for other
workloads. Reserve room for the store and all exports. Peak resident bytes
come from `wait4` for each CLI process. The OS page cache is left in place.

### Graph and pipeline

The `graph` workload measures persistence, loading, reverse lookup and SCC resolution
only. The `pipeline` workload also compiles and verifies the graph. Every row reports
elapsed monotonic nanoseconds, closed-store bytes and cumulative peak resident bytes
in the parent process. The worker's memory is outside this count. File creation and
SQLite synchronization are included in graph writes. Loading validates the graph.
The process reopens the store between phases. OS page caches remain in place.

The optional full million-node chain compiles 999,996 functions. Reserve ample
space on the filesystem used for temporary files. The [measured
runs](RESULTS.md#one-million-nodes-through-the-compiler) used about 20 GiB
in the closed store alone. SQLite may need extra space for its write-ahead
log. The run at `96f1cb9` took 3,093 seconds. The earlier shared-connection
run at `67fea09` took 5,878 seconds. Use the corresponding binaries when
reproducing each trial.

```sh
python3 benchmarks/run.py --bin build/release --sizes 1000000 --shapes chain --jobs 4 > build/million-chain.jsonl
python3 benchmarks/summarize.py --phases build/million-chain.jsonl
```

The `--phases` view shows graph write, load, compilation, verification and
fresh comparison times in seconds. Use it for longer pipeline runs. Each
column uses the median across repeats. C+V uses the combined time of each
trial before taking the median. The warm row has no write or separate fresh
run. It uses the cold snapshot's independent result.

## Cross-process verification and publication

```sh
python3 benchmarks/restart.py --bin build/release --nodes 10000 --edits 5
python3 benchmarks/restart.py --bin build/release --nodes 1000000 --edits 5 > build/restart.jsonl
```

The restart trial writes the deterministic graph once, verifies it cold, starts
a new process to verify it again, and changes the leaf test several times.
Each edit invokes the normal `graphc apply` with specification access. Each
reopen runs `graphc verify --verbose`. Elapsed time includes process startup,
opening the store, verification, any transaction and process shutdown. A final
cache-disabled verification compares the complete evidence and diagnostics.
Only trust a trial that ends in a `complete` record with `matches_disabled`.
Use `--keep NEW_DIR` to retain the graph. The default deletes the temporary
directory at the end of the run.

Verification checks every function and the four attached obligations. It only
compiles the two functions needed for those tests. Use the pipeline workload
above for full code generation. Validation summaries report the number of
carried type checks separately from ordinary query hits.

## Graphs and checks

Sizes count all nodes. For a graph of size N, N−4 pure functions form a chain, binary
tree, overlapping two-successor DAG (`shared`), many callers of one leaf (`fanout`),
or a sequence of mutually recursive pairs ending in two acyclic functions
(`recursive`). The remaining nodes are two tests and two contracts. They cover the
leaf and its direct caller. That caller's proof relies exclusively on the leaf's
contract. The fixed number of obligations isolates changes in graph and artifact
work. No claim is made about test coverage of the other functions or proof of
recursive termination. Full-graph linking is outside these measurements.

1. Cold compilation runs all units. Cold verification checks all function types and
   effects, runs tests and establishes both contracts. It can reuse the artifacts
   and type checks from compilation. Each stage has its own engine.
2. Warm compilation and verification use new engines. Both must execute zero queries.
   A third engine measures lookup-only type checking using the warm store. Divide
   `lookup_ns` by `lookup_count` for the mean elapsed cost per validation at that
   worker count, including scheduling, trace replay, blob reads and digest checks.
3. Edit the leaf's behavior on negative inputs, outside the verified domain.
   In the fan-out case this edits the common target. Exactly one unit recompiles,
   both tests rerun, and only the leaf proof is recomputed.
4. Rewrite the same leaf's positive branch with equivalent modular arithmetic.
   Check the same invalidation boundary.
5. Replace the leaf test's input and expected result. One test must run without
   compilation or proof work.

For each distinct snapshot, a second pass disables both in-memory and persistent query
reuse. Compare every native object digest, verification key, status, detail and evidence
digest. The warm phase compares against the cold phase's independent results. Disabled
verification includes the compiler and solver work that nested requests repeat.
Missing results, changed outputs or unexpected execution counts fail the process.

## Verification on every function

```sh
python3 benchmarks/run.py --mode evidence --sizes 96 768 3072 12288 --jobs 4 > build/evidence.jsonl
python3 benchmarks/summarize.py build/evidence.jsonl
```

In this workload a third of the nodes are functions, a third are tests and a
third are contracts. Each function has one of each obligation. Choose a multiple
of six so the same number of functions can be arranged in two ways. With
`pairs`, each caller uses a different leaf. With `fanout`, every caller uses
the same leaf. Each caller proof relies on the guarantee of its own callee.
The same five phases and cache-disabled comparisons apply under the `critical`
policy. Each test links one or two objects in its own bounded worker.

Both implementation edits must recompile one function and check exactly one
contract. Two tests must run for the last pair, or every test for a change to
the shared leaf. A test edit must rerun just that test in both arrangements.
The driver checks those counts and the identity of the recompiled and reproved
unit. The report's times cover the verification stage alone. The counters cover
both compilation and verification. Each distinct snapshot also executes all
the tests independently. Large trials start many worker processes.

## Historical cache inspection

```sh
python3 benchmarks/history.py --bin build/release --versions 8 16 32 64 --trials 5
```

The driver persists successive compiled revisions of a single function.
It times `graph.preview` and `graph.explain` on an additional edit for
which there is no compiled object. It checks that inspection executes no
queries and that validation counts grow at most linearly for this chain.
After measuring, the driver compiles the pending edit with and without
reuse, compares the objects and checks both executions. Use
`--reference OTHER_BIN_DIR` to measure an earlier build against the same
histories. Both builds must have compatible query identities and APIs.
The comparison checks the full inspection results apart from counters.

## MCP tokens

The optional tokenizer is outside the compiler and CI dependency set. Run it locally.

```sh
python3 -m venv build/bench-venv
build/bench-venv/bin/python -m pip install tiktoken==0.14.0
build/bench-venv/bin/python examples/agent.py --bin build/release --tokens
build/bench-venv/bin/python benchmarks/tokens.py --runs 9 --compare-selection > build/mcp.jsonl
python3 benchmarks/summarize.py build/mcp.jsonl
```

This counts `o200k_base` tokens per raw newline-delimited message for Demo F's active
MCP session. It includes initialization, tool discovery and both the structured and
text result representations by default. The paired driver repeats the same workflow
with the `--structured-only` option, omitting duplicate text for supporting clients.
With `--compare-selection` the driver also measures both response formats using
the 16 selected tools for Demo F. Requests go to GraphC and responses come from GraphC.
Setup of the initial graph and the independent final restart check are excluded.
The tokenizer can download its vocabulary on first use. No program is sent to a model.
Random UUIDs make the exact token count vary between runs. Actual billing depends
on how a client formats and routes messages.

### Batch names and review

```sh
build/bench-venv/bin/python benchmarks/references.py --functions 16 --runs 7 > build/refs.jsonl
```

This driver creates a chain of unary functions with a direct test at
each level. It pairs each batch using short names with the same program
using the assigned UUIDs. The two snapshots must match and their final
functions must execute correctly. Each row gives request and response
bytes and `o200k_base` tokens from one pair, using structured results only.

- `batch` uses one full `graph.batch` exchange.
- `summary` asks the server to omit the per-change rows.
- `repeat` previews one row of impact and sends the changes again with
  the returned review digest and any name bindings.
- `stage_review` uses the same preview followed by the digest alone
  with the transaction handle.

Only these exchanges count. Initialization, discovery, opening the
transaction and the execution cross-check are outside the measurement.
Run with 1–128 functions. These rows have a separate format from the
whole-session measurements above.

## Checking helper edits after verification

```sh
python3 benchmarks/guards.py --bin build/release --nodes 100000 --trials 5 > build/guards.jsonl
```

This stages a single change through `graph.batch` in a new MCP process
for each sample, after a separate process has verified the database.
Compare the same edit with and without local indexes, alternating which
runs first. Each trial uses a distinct body. Both modes must execute
one query and return the same change summaries and draft digest. Each
draft is aborted and the branch head checked. The timer excludes
seeding, verification, opening the process, opening the transaction and
aborting it. The chain and fan-out fixtures contain no assertions.
This measures the cost of establishing that a helper change requires
no assertion review.

## Agent working set

```sh
for trial in 1 2 3 4 5; do
  python3 benchmarks/run.py --mode authoring --sizes 1000 100000 --shapes fanout --jobs 1
done > build/authoring.jsonl
python3 benchmarks/summarize.py build/authoring.jsonl
```

This workload records native session latency for initial and repeated discovery,
five-item pages, reverse and transitive impact queries, opening a draft, staging
one implementation edit, reading the draft twice and inspecting its diff. It aborts
the draft and checks that the original revision remains visible. Transport time,
fixture creation and process startup are outside the timed requests.

The report tool consumes a single workload per JSON Lines file. Pipeline, graph
and evidence trials must contain all five phases in order. Trials with the same
size and topology must use the same five snapshot digests, including across worker
counts. The tool rejects mixed targets, reported comparison failures, warm
executions, incomplete lookups and evidence of any reuse in a disabled pass.
Repeated trials report median elapsed times. Use one compiler configuration and
machine per file. Keep the raw data locally to inspect variance and stage-specific
counters.

For the full cross-process trial, add `--build` to the restart command. After
cold verification it compiles every remaining unit, reopens the catalog,
checks reuse after test edits, and compares the object-set digest with a
cache-disabled build. It also changes the implementation outside the leaf's
precondition and compares the updated catalog and evidence against fresh
builds. Reserve space comparable to the full pipeline trial at the same size.


## Serial MCP agent throughput

Run with matched GraphC binaries in one directory and capture JSON Lines.

```sh
python3 -B benchmarks/throughput.py --self-test
python3 -B benchmarks/throughput.py --bin build/dev --runs 3 --quick-calls 10 --commit-runs 5 --agents 2 --hold-ms 10 > build/throughput.jsonl
```

The latency workload uses `examples/sensor.json` and an offline FIFO provider.
The provider acknowledges that it is blocking a live call. The client sends a
quick query on that same connection and releases the provider after the
configured hold. The p50 and p95 include the hold and the quick call's wait
behind the slow request. The transport self-test checks ordering through
acknowledgments and exercises a bounded missing-request failure.

The publication workload uses the tracked `examples/release.json` and
`examples/release-api.json` fixtures as a deterministic offline Wendy substitute.
Each independent agent edits a separate temporary database under the release
policy. The timer begins after setup and covers preview, staging, verification
and commit. The aggregate verified changes per minute uses the shared wall
interval across those agents. Warm runs prime caches. Fresh runs use
`--no-cache`. Both workloads report request counts and request/response UTF-8
wire bytes during measured operations.
