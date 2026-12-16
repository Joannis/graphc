# Measured behavior on Apple Silicon

Measured on 16 December 2026 on an Apple M4 Max with 16 CPU cores, 48 GiB RAM,
macOS 27.0.1, Apple Clang 21, LLVM and MLIR 22.1.8, SQLite 3.54.0 and Z3 4.16.0.
The target was `arm64-apple-darwin27.0.0`, generic CPU, machine optimization level 0.
The C++ measurements in this section use the release binaries from `1c884f3`.
The MCP comparison uses `4b17391`, which added compact responses.
These are local observations. Builds and VM tests ran concurrently for parts of the
experiment. There was no CPU pinning or OS page-cache reset.

**All 100 pipeline measurements matched cache-disabled execution.** This includes
every native object digest, verification key, status, detail and evidence digest.
The 20 warm builds ran no compiler, verifier, test, solver or JIT work. Validation
was substantial. On the 100,000-node chain it took 8.68 seconds to validate
compilation and 4.07 seconds to validate verification. That run reused 499,990
queries across the two engines.

The [workload description](README.md) explains the five topologies and exact edits.
Every graph has N−4 compiled functions but just two tests and two contracts. Verification
includes checking every function's type and effects. The other functions are outside
the four obligations. These results do not measure proving an entire large program.

## Reading the tables

- Each size and shape in the matrix has one trial. C is compilation, V is verification.
  V starts after C with a new engine and can reuse C's work. Timings exclude opening
  the graph. Disabled C+V uses the original snapshot, bypasses all query caches and
  does no result persistence. This helps explain why cold writes can cost more than
  a fresh build. Warm comparisons use the disabled pass for the identical cold snapshot.
- Lookup divides the elapsed time of a separate lookup-only type check by the number
  of units. Peak is cumulative parent RSS, including the independent comparisons.
  Store size is measured after closing SQLite after all five phases. Both are in MiB.
- Each edit time adds graph write, reopen, compilation and verification. The final two
  columns break out the write and load within the first edit. Leaf means the shared
  target for fanout. Equivalent means a contract-preserving implementation rewrite.
  Instrumentation for SCC traversal, index comparisons and disabled runs is excluded.
- Reuse counts persistent hits across C and V, excluding in-memory hits. Counts were
  identical for every topology at a given size. Each function edit executed one type
  check, three compiler stages, both tests and just the leaf contract query. The test
  edit executed only the changed test. The totals cover all units, including those
  outside the root's immediate callers.

## Compilation and verification

| Nodes | Shape | Jobs | Cold C ms | Warm C ms | Cold V ms | Warm V ms | Disabled C+V ms | Lookup µs | Store MiB | Peak MiB |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 100 | chain | 4 | 31.40 | 4.56 | 15.74 | 1.95 | 35.96 | 17.03 | 2.1 | 83.9 |
| 100 | fanout | 4 | 30.71 | 3.72 | 14.80 | 1.77 | 35.98 | 16.44 | 2.0 | 83.7 |
| 100 | recursive | 4 | 33.96 | 4.49 | 15.51 | 1.81 | 38.85 | 16.41 | 2.1 | 84.7 |
| 100 | shared | 4 | 32.78 | 4.07 | 15.71 | 1.80 | 37.92 | 16.20 | 2.2 | 84.3 |
| 100 | tree | 4 | 32.95 | 4.09 | 15.16 | 1.82 | 36.77 | 16.77 | 2.1 | 84.2 |
| 1000 | chain | 4 | 381.08 | 53.32 | 35.81 | 25.55 | 202.87 | 25.22 | 20.1 | 102.8 |
| 1000 | fanout | 4 | 387.85 | 55.48 | 34.77 | 23.78 | 202.47 | 23.80 | 19.6 | 99.9 |
| 1000 | recursive | 4 | 400.11 | 58.73 | 37.29 | 26.86 | 217.62 | 26.10 | 20.8 | 106.3 |
| 1000 | shared | 4 | 413.84 | 56.08 | 36.08 | 26.05 | 222.60 | 24.68 | 21.5 | 107.3 |
| 1000 | tree | 4 | 387.45 | 52.73 | 35.27 | 23.02 | 212.80 | 22.77 | 20.4 | 105.0 |
| 10000 | chain | 4 | 6,708.02 | 643.87 | 308.50 | 308.03 | 1,801.24 | 29.79 | 201.4 | 206.2 |
| 10000 | fanout | 4 | 6,730.07 | 685.37 | 320.35 | 312.81 | 1,798.40 | 30.77 | 195.1 | 205.2 |
| 10000 | recursive | 4 | 6,855.73 | 684.91 | 319.79 | 311.90 | 1,935.89 | 30.72 | 207.3 | 218.4 |
| 10000 | shared | 4 | 6,995.60 | 676.65 | 325.80 | 310.15 | 1,993.61 | 30.30 | 214.4 | 231.9 |
| 10000 | tree | 4 | 6,706.96 | 627.71 | 300.53 | 280.11 | 1,871.47 | 27.81 | 202.8 | 202.1 |
| 100000 | chain | 4 | 99,921.25 | 8,683.68 | 4,401.60 | 4,068.58 | 20,973.60 | 39.15 | 2,014.8 | 1,249.3 |
| 100000 | fanout | 4 | 103,136.87 | 8,691.79 | 4,040.08 | 3,778.63 | 19,427.35 | 36.69 | 1,950.9 | 1,239.9 |
| 100000 | recursive | 4 | 90,353.14 | 8,017.84 | 3,406.81 | 3,523.34 | 19,368.36 | 33.95 | 2,075.1 | 1,364.0 |
| 100000 | shared | 4 | 97,302.32 | 7,991.78 | 3,499.58 | 3,544.94 | 19,701.78 | 38.20 | 2,144.6 | 1,376.4 |
| 100000 | tree | 4 | 99,776.07 | 7,907.18 | 3,255.40 | 3,280.04 | 18,430.20 | 31.87 | 2,030.0 | 1,325.0 |

## Elapsed time after an edit

| Nodes | Shape | Jobs | Leaf ms | Equivalent ms | Test ms | Leaf write ms | Leaf load ms |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 100 | chain | 4 | 24.83 | 25.74 | 22.41 | 3.07 | 0.67 |
| 100 | fanout | 4 | 23.80 | 23.54 | 22.01 | 3.28 | 0.61 |
| 100 | recursive | 4 | 24.13 | 23.14 | 22.81 | 2.96 | 0.73 |
| 100 | shared | 4 | 24.95 | 24.90 | 22.89 | 3.61 | 0.74 |
| 100 | tree | 4 | 24.78 | 24.45 | 21.83 | 3.39 | 0.64 |
| 1000 | chain | 4 | 105.27 | 106.80 | 107.89 | 8.50 | 3.39 |
| 1000 | fanout | 4 | 103.09 | 101.62 | 103.34 | 8.18 | 3.04 |
| 1000 | recursive | 4 | 107.23 | 109.09 | 109.83 | 10.89 | 4.44 |
| 1000 | shared | 4 | 109.96 | 113.88 | 112.11 | 10.95 | 4.95 |
| 1000 | tree | 4 | 102.57 | 102.72 | 105.43 | 10.27 | 3.99 |
| 10000 | chain | 4 | 1,057.69 | 1,053.47 | 1,065.00 | 72.16 | 32.80 |
| 10000 | fanout | 4 | 1,074.67 | 1,082.30 | 1,090.75 | 47.95 | 25.96 |
| 10000 | recursive | 4 | 1,116.14 | 1,127.80 | 1,142.07 | 81.84 | 42.58 |
| 10000 | shared | 4 | 1,117.34 | 1,138.36 | 1,225.26 | 89.94 | 51.69 |
| 10000 | tree | 4 | 1,035.09 | 1,029.69 | 1,053.66 | 78.32 | 38.29 |
| 100000 | chain | 4 | 14,035.18 | 13,230.24 | 13,133.42 | 1,035.91 | 446.72 |
| 100000 | fanout | 4 | 12,108.24 | 12,361.19 | 12,187.15 | 519.00 | 280.61 |
| 100000 | recursive | 4 | 12,946.66 | 13,488.00 | 14,352.95 | 1,243.58 | 549.06 |
| 100000 | shared | 4 | 13,270.46 | 13,622.81 | 13,790.19 | 1,399.62 | 655.46 |
| 100000 | tree | 4 | 13,103.85 | 12,764.97 | 12,398.21 | 1,187.87 | 497.65 |

## Executed / reused queries

| Nodes | Cold | Warm | Leaf | Equivalent | Test |
| --- | --- | --- | --- | --- | --- |
| 100 | 388 / 102 | 0 / 490 | 7 / 483 | 7 / 483 | 1 / 489 |
| 1000 | 3,988 / 1,002 | 0 / 4,990 | 7 / 4,983 | 7 / 4,983 | 1 / 4,989 |
| 10000 | 39,988 / 10,002 | 0 / 49,990 | 7 / 49,983 | 7 / 49,983 | 1 / 49,989 |
| 100000 | 399,988 / 100,002 | 0 / 499,990 | 7 / 499,983 | 7 / 499,983 | 1 / 499,989 |

## Parallel scaling

| Nodes | Shape | Jobs | Runs | Cold C ms | Warm C ms | Cold V ms | Warm V ms | Lookup µs | Cold C range ms |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1000 | chain | 1 | 5 | 896.74 | 41.83 | 47.68 | 17.60 | 16.79 | 891.59–951.34 |
| 1000 | chain | 2 | 5 | 560.88 | 54.98 | 36.91 | 25.85 | 25.01 | 559.79–674.87 |
| 1000 | chain | 4 | 5 | 386.40 | 55.74 | 36.55 | 26.16 | 25.83 | 383.86–390.82 |
| 1000 | chain | 8 | 5 | 310.85 | 57.04 | 37.58 | 26.70 | 25.83 | 309.06–317.06 |
| 1000 | chain | 16 | 5 | 269.97 | 57.81 | 39.05 | 26.83 | 26.02 | 265.30–281.77 |

The scaling and authoring tables give medians across five fresh trials per row.
For the 1,000-node chain, median cold compilation fell from 896.74 ms at one worker
to 269.97 ms at 16. The fastest warm compilation here used just one worker. The
shared SQLite connection serializes lookups, and worker scheduling has a cost.
The data does not establish a single best worker count.

## Authoring latency in milliseconds

| Nodes | Shape | Runs | open_search | search | repeat_query | reverse | impact | mutation | repeat_draft | diff |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1000 | fanout | 5 | 2.9902 | 0.0162 | 0.0328 | 0.0101 | 0.0605 | 1.1898 | 0.0012 | 0.3497 |
| 100000 | fanout | 5 | 281.0780 | 0.5534 | 5.0089 | 0.0715 | 5.7491 | 20.1515 | 0.0010 | 18.4458 |

In the fan-out fixture `open_search` includes the first graph load. `search` fetches
another five-item page from the same view. `repeat_query` retrieves the subject's
interface and obligations. `reverse` and `impact` return up to five results with
totals. The draft read selects just the body. Staging and diff still inspect the
snapshot. Timings exclude IPC.

## Demo F wire tokens

| Mode | Runs | Request tokens | Response tokens |
| --- | --- | --- | --- |
| Default | 7 | 1361 | 12393 |
| Structured only | 7 | 1382 | 7437 |

Medians of seven paired runs using the local `o200k_base` tokenizer.
The requests contain fresh UUIDs. Response counts include tool discovery. The
default includes a text copy of the structured result. The compact mode omits
that copy. Counts describe the wire traffic for this workflow. Billing depends on the client and model.

Seven more pairs on `7cc27b7` include branch discovery and query explanations
in the tool catalog. The median request and response counts were 1,362 and 12,662
tokens in default mode, and 1,397 and 7,677 with structured results only.

## Graph storage and resolution

| Nodes | Shape | Jobs | Write s | Load s | SCC s | Reverse ms | Edges | Leaf write s | Store MiB | Peak MiB |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1000000 | chain | 1 | 32.62 | 6.99 | 5.34 | 0.11 | 3 | 19.20 | 1,640.1 | 1,620.2 |
| 1000000 | fanout | 1 | 7.51 | 3.05 | 0.88 | 280.14 | 999997 | 5.88 | 995.4 | 1,577.2 |
| 1000000 | recursive | 1 | 39.38 | 7.75 | 4.81 | 0.08 | 3 | 20.80 | 1,906.0 | 1,911.7 |
| 1000000 | shared | 1 | 49.24 | 9.61 | 5.56 | 0.09 | 4 | 23.64 | 2,196.6 | 2,270.3 |
| 1000000 | tree | 1 | 29.94 | 6.69 | 2.89 | 0.11 | 3 | 17.81 | 1,720.1 | 2,028.0 |

The million-node structural trials run without compilation. Write, load, SCC and
reverse are the first phase's individual timings. Reverse counts direct incoming
edges to the leaf, including its test and contract. The high fan-out fixture
shares revision bytes between most callers, while each UUID keeps a binding.
Leaf write times include copying all bindings into a new snapshot. The current
schema trades costly large commits for simple history and snapshot isolation.

## Paired cache reader trials

The initial runs above showed high validation cost even with zero warm executions.
The follow-up used a 10,000-node chain at four jobs with five fresh stores per
revision. The order alternated in each pair. The two builds used the same
machine and release configuration. These trials ran during the large chain
experiment, with additional builds and other activity on the machine.

| Revision | Cold C ms | Warm C ms | Cold V ms | Warm V ms | Lookup µs | Peak MiB |
| --- | --- | --- | --- | --- | --- | --- |
| `4fb0678` shared connection | 3,563.95 | 590.79 | 283.94 | 268.33 | 25.86 | 231.3 |
| `1b5ad01` independent readers | 3,713.31 | 199.23 | 138.85 | 99.01 | 9.76 | 216.3 |

| Revision | Leaf ms | Equivalent ms | Test ms | Disabled C+V ms | Store MiB |
| --- | --- | --- | --- | --- | --- |
| `4fb0678` | 952.78 | 999.81 | 1,009.29 | 1,907.69 | 201.6 |
| `1b5ad01` | 438.83 | 464.49 | 476.86 | 1,891.57 | 201.6 |

The medians include a higher cold compilation time with independent readers.
Warm validation and edits took less time. All 50 phase comparisons matched
cache-disabled execution. Each warm phase reused 49,990 persistent results
and executed zero queries. Both versions executed seven queries after each
function edit and one after a test edit. These are elapsed times on this
workload, with no attempt to remove the effect of contention. See the
[reader lifecycle](../docs/rfcs/0003-query-engine.md#parallel-reads).

## Larger chain after the cache changes

These are individual four-worker runs of the 100,000-node chain at two
additional revisions. The first includes bounded query payloads and larger
SQLite write groups. The second includes independent readers and ran while
the million-node pipeline experiment was active. Both used the same
topology, obligations and disabled comparisons as the original matrix.

| Revision | Cold C ms | Warm C ms | Cold V ms | Warm V ms | Lookup µs | Peak MiB | Store MiB |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `67fea09` | 67,098.51 | 8,360.36 | 3,815.65 | 3,821.88 | 36.55 | 910.1 | 2,015.1 |
| `7cc27b7` | 75,364.85 | 2,373.20 | 1,459.29 | 1,298.52 | 12.55 | 879.4 | 2,016.8 |

| Revision | Leaf ms | Equivalent ms | Test ms | Disabled C+V ms |
| --- | --- | --- | --- | --- |
| `67fea09` | 12,922.55 | 13,263.36 | 13,656.89 | 17,862.41 |
| `7cc27b7` | 4,997.92 | 5,269.37 | 5,303.17 | 18,453.59 |

The warm runs executed zero queries and reused 499,990 persistent results
across compilation and verification. Both function edits ran seven queries.
The test edit ran one. All ten phase comparisons matched.

## Reproduction

Build the release preset at the recorded revisions. Follow the [benchmark commands](README.md)
with the corresponding binary directories passed to `--bin`. The table renderer
`benchmarks/summarize.py` was added in `c3e246c` and reads the saved JSON Lines.
The report omits transport setup, worker memory, filesystem cache state and any
claim about other hardware. Measurements from older revisions describe those
specific binaries.
