# Measured behavior on Apple Silicon

Measured on 16 December 2026 on an Apple M4 Max with 16 CPU cores, 48 GiB RAM,
macOS 27.0.1, Apple Clang 21, LLVM and MLIR 22.1.8, SQLite 3.54.0 and Z3 4.16.0.
The target was `arm64-apple-darwin27.0.0`, generic CPU, machine optimization level 0.
The matrix, scaling and authoring trials used the `7cc27b7` release binaries.
The additional workloads and revision comparisons identify their own builds below.
These are local observations. Builds and VM tests ran concurrently for parts of the
experiment. There was no CPU pinning or OS page-cache reset.

**All 100 phases of the main matrix matched cache-disabled execution.** This includes
every native object digest, verification key, status, detail and evidence digest.
The 20 warm builds ran no compiler, verifier, test, solver or JIT work. Validation
was substantial. On the 100,000-node chain it took 2.37 seconds to validate
compilation and 1.30 seconds to validate verification. That run reused 499,990
queries across the two engines. A fresh pass with caching disabled took 18.45
seconds. Persisting the cold results took 76.82 seconds including compilation
and verification.

On the [one-million-node chain](#one-million-nodes-through-the-compiler) at
`96f1cb9`, the warm pass reused 4,999,990 query results in 95.40 seconds.
The same snapshot took 176.59 seconds with caching disabled. The cold pass
including persistence took 1,806.83 seconds. The older shared-connection run
spent more time on warm validation than on fresh execution.

The [workload description](README.md) explains the five topologies and exact edits.
Each main matrix graph has N−4 compiled functions and just two tests and two contracts. Verification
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
| 100 | chain | 4 | 35.99 | 3.82 | 16.08 | 1.82 | 36.72 | 17.11 | 2.1 | 84.6 |
| 100 | fanout | 4 | 31.60 | 3.82 | 15.53 | 1.87 | 38.10 | 16.96 | 2.0 | 85.0 |
| 100 | recursive | 4 | 32.46 | 4.00 | 15.23 | 1.85 | 40.39 | 16.97 | 2.1 | 85.8 |
| 100 | shared | 4 | 33.28 | 4.11 | 15.44 | 1.83 | 38.64 | 16.47 | 2.2 | 86.8 |
| 100 | tree | 4 | 31.98 | 4.08 | 15.17 | 1.83 | 38.84 | 16.59 | 2.1 | 85.4 |
| 1000 | chain | 4 | 257.02 | 18.11 | 22.52 | 8.50 | 212.40 | 8.23 | 20.2 | 119.5 |
| 1000 | fanout | 4 | 259.40 | 17.53 | 23.03 | 8.53 | 210.58 | 7.89 | 19.6 | 119.7 |
| 1000 | recursive | 4 | 266.43 | 17.84 | 23.14 | 8.74 | 222.93 | 9.08 | 20.8 | 122.0 |
| 1000 | shared | 4 | 275.08 | 18.32 | 23.40 | 8.84 | 234.64 | 8.42 | 21.5 | 126.0 |
| 1000 | tree | 4 | 265.47 | 18.12 | 23.45 | 8.66 | 224.88 | 8.52 | 20.3 | 124.4 |
| 10000 | chain | 4 | 3,287.94 | 197.60 | 106.90 | 97.04 | 1,882.36 | 9.31 | 201.7 | 215.7 |
| 10000 | fanout | 4 | 3,250.63 | 201.97 | 108.20 | 96.78 | 1,880.50 | 9.58 | 195.3 | 217.3 |
| 10000 | recursive | 4 | 3,469.07 | 200.97 | 106.91 | 98.98 | 2,002.19 | 9.71 | 207.2 | 225.1 |
| 10000 | shared | 4 | 3,566.62 | 202.08 | 107.57 | 96.82 | 2,068.36 | 9.64 | 214.4 | 239.1 |
| 10000 | tree | 4 | 3,401.97 | 199.43 | 101.43 | 90.06 | 1,935.41 | 8.71 | 202.8 | 229.3 |
| 100000 | chain | 4 | 75,364.85 | 2,373.20 | 1,459.29 | 1,298.52 | 18,453.59 | 12.55 | 2,016.8 | 879.4 |
| 100000 | fanout | 4 | 72,427.29 | 2,408.68 | 1,240.33 | 1,256.09 | 18,353.14 | 12.26 | 1,952.1 | 854.6 |
| 100000 | recursive | 4 | 80,753.62 | 3,109.79 | 1,147.15 | 1,708.84 | 21,641.05 | 15.40 | 2,073.8 | 900.9 |
| 100000 | shared | 4 | 74,683.77 | 2,361.72 | 1,175.04 | 1,178.98 | 20,434.36 | 11.28 | 2,144.4 | 1,041.2 |
| 100000 | tree | 4 | 70,059.52 | 2,372.49 | 1,142.35 | 1,125.85 | 19,026.59 | 10.61 | 2,028.2 | 869.3 |

## Elapsed time after an edit

| Nodes | Shape | Jobs | Leaf ms | Equivalent ms | Test ms | Leaf write ms | Leaf load ms |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 100 | chain | 4 | 25.13 | 25.23 | 24.87 | 3.67 | 0.64 |
| 100 | fanout | 4 | 25.34 | 25.10 | 22.66 | 3.51 | 0.60 |
| 100 | recursive | 4 | 25.61 | 25.32 | 22.85 | 3.64 | 0.73 |
| 100 | shared | 4 | 25.89 | 24.85 | 24.03 | 3.80 | 0.78 |
| 100 | tree | 4 | 26.38 | 25.22 | 23.20 | 4.23 | 0.70 |
| 1000 | chain | 4 | 55.68 | 54.95 | 53.37 | 10.08 | 3.35 |
| 1000 | fanout | 4 | 54.51 | 52.56 | 51.32 | 8.45 | 2.93 |
| 1000 | recursive | 4 | 57.67 | 60.46 | 56.83 | 11.03 | 4.13 |
| 1000 | shared | 4 | 60.23 | 58.48 | 57.30 | 13.11 | 4.87 |
| 1000 | tree | 4 | 55.37 | 55.46 | 53.85 | 9.36 | 3.82 |
| 10000 | chain | 4 | 420.50 | 419.23 | 424.48 | 78.21 | 33.43 |
| 10000 | fanout | 4 | 385.14 | 385.52 | 383.80 | 48.79 | 26.34 |
| 10000 | recursive | 4 | 453.79 | 442.89 | 455.35 | 91.75 | 43.27 |
| 10000 | shared | 4 | 463.71 | 466.50 | 470.89 | 99.73 | 50.33 |
| 10000 | tree | 4 | 427.11 | 425.59 | 426.28 | 83.92 | 39.50 |
| 100000 | chain | 4 | 4,997.92 | 5,269.37 | 5,303.17 | 964.14 | 414.62 |
| 100000 | fanout | 4 | 4,432.85 | 4,431.64 | 4,711.93 | 516.16 | 281.41 |
| 100000 | recursive | 4 | 5,914.33 | 5,925.85 | 7,098.55 | 1,405.03 | 587.42 |
| 100000 | shared | 4 | 5,339.70 | 5,910.94 | 6,041.09 | 1,229.99 | 624.61 |
| 100000 | tree | 4 | 4,893.27 | 5,121.22 | 5,297.47 | 1,042.17 | 479.01 |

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
| 1000 | chain | 1 | 5 | 758.99 | 42.75 | 50.85 | 18.07 | 17.19 | 751.06–770.85 |
| 1000 | chain | 2 | 5 | 438.27 | 27.80 | 28.13 | 13.03 | 12.09 | 427.77–453.95 |
| 1000 | chain | 4 | 5 | 258.64 | 18.11 | 22.80 | 8.55 | 8.09 | 255.94–276.47 |
| 1000 | chain | 8 | 5 | 181.72 | 52.10 | 38.07 | 23.09 | 23.42 | 179.58–188.01 |
| 1000 | chain | 16 | 5 | 164.79 | 48.46 | 38.57 | 22.30 | 21.65 | 148.52–172.41 |

The scaling and authoring tables give medians across five fresh trials per row.
For the 1,000-node chain, median cold compilation fell from 758.99 ms at one worker
to 164.79 ms at 16. The fastest warm compilation here used four workers. With
996 independent units, the two- and four-worker batches exceeded the threshold
of 128 requests per worker for independent readers. Eight- and 16-worker
batches shared a connection. These timings depend on workload size and contention.

## Authoring latency in milliseconds

| Nodes | Shape | Runs | open_search | search | repeat_query | reverse | impact | mutation | repeat_draft | diff |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1000 | fanout | 5 | 2.9296 | 0.0144 | 0.0324 | 0.0103 | 0.0646 | 1.2269 | 0.0011 | 0.3272 |
| 100000 | fanout | 5 | 281.0503 | 0.4418 | 6.0330 | 0.0722 | 6.1357 | 22.9895 | 0.0012 | 19.5969 |

In the fan-out fixture `open_search` includes the first graph load. `search` fetches
another five-item page from the same view. `repeat_query` retrieves the subject's
interface and obligations. `reverse` and `impact` return up to five results with
totals. The draft read selects just the body. Staging and diff still inspect the
snapshot. Timings exclude IPC.

### Search across one million nodes

On 16 December 2026, three paired runs of `discovery.py` compared release
builds on a 48 GB Apple M4 Max. Each used the same seeded chain on local
storage with a warm OS file cache. The store held 999,996 named functions,
two contracts and two tests. The default search requested one function
matching `bench.fn.999995`. The two builds returned identical JSON, including
the node revision and snapshot. Exact name and full UUID selected the same page.

| CLI search | Commit | Min ms | Median ms | Max ms | Median peak RSS (decimal MB) |
| --- | --- | ---: | ---: | ---: | ---: |
| Default | `6ba47fa` | 9922.757 | 10130.729 | 10131.620 | 1343.9 |
| Default | `7dd56a9` | 270.732 | 273.709 | 274.905 | 132.3 |
| Exact name | `7dd56a9` | 269.894 | 270.434 | 273.596 | 132.2 |
| UUID | `7dd56a9` | 144.590 | 147.277 | 149.055 | 99.3 |

CLI timings include process startup, opening the view and returning the
answer. The harness measured elapsed time with `perf_counter_ns` and resident
memory with `wait4`. In three new structured-only MCP sessions at `7dd56a9`,
the first default search took 244.196–255.332 ms after initialization. Nine
repeats took 5.515–5.909 ms (median 5.678 ms) with metadata already in memory.
One UUID search in each warm session took 0.067–0.082 ms. These MCP timings
include stdio transport. The harness also checked last-page totals and draft
rename isolation. This experiment measured discovery only.

## Demo F wire tokens

| Mode | Runs | Request tokens | Response tokens |
| --- | --- | --- | --- |
| Default | 7 | 1360 | 12724 |
| Structured only | 7 | 1372 | 7733 |

Medians of seven paired runs on `2e20268` using the local `o200k_base` tokenizer.
The requests contain fresh UUIDs. Response counts include tool discovery. The
default includes a text copy of the structured result. The compact mode omits
that copy. Counts describe the wire traffic for this workflow. Billing depends
on the client and model.

## Verification with a test and contract per function

The [per-function workload](README.md#verification-on-every-function) used
`da418be` with the same compiler sources. Each function has a test and a
contract. The largest programs have 12,288 nodes. All 40 phases matched
cache-disabled object and evidence comparisons. The first table measures
the verification stage alone. Disabled uses the original snapshot. The
second table counts queries across compilation and verification.

A shared leaf edit in the 4,096-function graph reran **4,096 tests and one
proof**. In the independent pairs, editing a leaf reran **two tests and one
proof**. The second implementation edit produced the same counts. Both
graphs recompiled only the edited unit each time. Changing just one test
executed a single query in each graph. The warm phases validated 40,960
records each. Trials ran concurrently with the million-node pipeline and
some other builds. Small timing differences between phases include that
variation.

| Functions | Shape | Jobs | Runs | Cold ms | Warm ms | Leaf ms | Equivalent ms | Test ms | Disabled ms | Store MiB | Peak MiB |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 32 | fanout | 4 | 1 | 120.36 | 2.37 | 107.47 | 106.51 | 14.35 | 146.84 | 1.3 | 110.3 |
| 32 | pairs | 4 | 1 | 121.13 | 2.27 | 14.67 | 13.89 | 14.39 | 139.58 | 1.0 | 111.3 |
| 256 | fanout | 4 | 1 | 915.46 | 14.01 | 848.94 | 850.64 | 20.71 | 1,100.19 | 9.8 | 123.7 |
| 256 | pairs | 4 | 1 | 896.87 | 13.45 | 23.05 | 23.60 | 20.59 | 1,024.32 | 7.2 | 119.4 |
| 1024 | fanout | 4 | 1 | 3,611.53 | 42.70 | 3,361.00 | 3,340.27 | 49.78 | 4,357.52 | 39.0 | 162.2 |
| 1024 | pairs | 4 | 1 | 3,591.07 | 40.59 | 46.76 | 46.77 | 47.40 | 4,121.30 | 28.6 | 173.8 |
| 4096 | fanout | 4 | 1 | 15,866.29 | 199.65 | 13,954.55 | 13,917.44 | 223.58 | 18,137.75 | 155.4 | 253.6 |
| 4096 | pairs | 4 | 1 | 14,373.01 | 236.38 | 204.61 | 189.77 | 212.42 | 16,924.04 | 113.8 | 234.2 |

## Affected tests and executed / reused queries

| Functions | Shape | Jobs | Leaf tests | Cold | Warm | Leaf | Equivalent | Test |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 32 | fanout | 4 | 32 | 192 / 128 | 0 / 320 | 37 / 283 | 37 / 283 | 1 / 319 |
| 32 | pairs | 4 | 2 | 192 / 128 | 0 / 320 | 7 / 313 | 7 / 313 | 1 / 319 |
| 256 | fanout | 4 | 256 | 1,536 / 1,024 | 0 / 2,560 | 261 / 2,299 | 261 / 2,299 | 1 / 2,559 |
| 256 | pairs | 4 | 2 | 1,536 / 1,024 | 0 / 2,560 | 7 / 2,553 | 7 / 2,553 | 1 / 2,559 |
| 1024 | fanout | 4 | 1024 | 6,144 / 4,096 | 0 / 10,240 | 1,029 / 9,211 | 1,029 / 9,211 | 1 / 10,239 |
| 1024 | pairs | 4 | 2 | 6,144 / 4,096 | 0 / 10,240 | 7 / 10,233 | 7 / 10,233 | 1 / 10,239 |
| 4096 | fanout | 4 | 4096 | 24,576 / 16,384 | 0 / 40,960 | 4,101 / 36,859 | 4,101 / 36,859 | 1 / 40,959 |
| 4096 | pairs | 4 | 2 | 24,576 / 16,384 | 0 / 40,960 | 7 / 40,953 | 7 / 40,953 | 1 / 40,959 |

## Graph storage and resolution

| Nodes | Shape | Jobs | Write s | Load s | SCC s | Reverse ms | Edges | Leaf write s | Store MiB | Peak MiB |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1000000 | chain | 1 | 32.62 | 6.99 | 5.34 | 0.11 | 3 | 19.20 | 1,640.1 | 1,620.2 |
| 1000000 | fanout | 1 | 7.51 | 3.05 | 0.88 | 280.14 | 999997 | 5.88 | 995.4 | 1,577.2 |
| 1000000 | recursive | 1 | 39.38 | 7.75 | 4.81 | 0.08 | 3 | 20.80 | 1,906.0 | 1,911.7 |
| 1000000 | shared | 1 | 49.24 | 9.61 | 5.56 | 0.09 | 4 | 23.64 | 2,196.6 | 2,270.3 |
| 1000000 | tree | 1 | 29.94 | 6.69 | 2.89 | 0.11 | 3 | 17.81 | 1,720.1 | 2,028.0 |

These structural trials used `1c884f3` without compilation. Write, load, SCC and
reverse are the first phase's individual timings. Reverse counts direct incoming
edges to the leaf, including its test and contract. The high fan-out fixture
shares revision bytes between most callers, while each UUID keeps a binding.
Leaf write times include copying all bindings into a new snapshot. The current
schema trades costly large commits for simple history and snapshot isolation.

## Paired cache reader trials

The earlier `1c884f3` matrix is preserved in the report at `505ff5a`. It showed
high validation cost even with zero warm executions. The paired follow-up
used a 10,000-node chain at four jobs with five fresh stores per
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

This compares two individual four-worker runs of the 100,000-node chain.
The first includes bounded query payloads and larger SQLite write groups.
The second is the same trial reported in the main matrix. It includes
independent readers and ran while the million-node pipeline experiment was
active. Both used the same topology, obligations and disabled comparisons.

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

## One million nodes through the compiler

The two runs compiled 999,996 functions in a chain, with two tests and two
contracts covering the leaf and its direct caller. Both used four workers.
The benchmark built every object and checked all function types. Only the
two short test paths ran in the JIT. The worker's call depth limit remains
256. Times are seconds. The warm row shares the cold snapshot's disabled
comparison. Totals use unrounded nanoseconds.

### Independent readers

At `96f1cb9`, the compiler validated and retrieved 4,999,990 records across
the two warm engines in 95.40 seconds. A separate lookup-only pass took
35.52 seconds for 999,996 type checks. The cold pass including persistence
was considerably more expensive than fresh execution without cache writes.

| Phase | Write | Load | C | V | C+V | Disabled C+V | Executed | Reused |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Cold | 24.55 | 5.55 | 1,775.04 | 31.79 | 1,806.83 | 176.59 | 3,999,988 | 1,000,002 |
| Warm | — | 11.73 | 59.37 | 36.04 | 95.40 | — | 0 | 4,999,990 |
| Leaf | 23.63 | 5.73 | 59.58 | 34.33 | 93.91 | 177.52 | 7 | 4,999,983 |
| Equivalent | 26.69 | 5.79 | 59.19 | 34.47 | 93.66 | 177.76 | 7 | 4,999,983 |
| Test only | 29.02 | 5.76 | 59.45 | 34.21 | 93.65 | 177.10 | 1 | 4,999,989 |

Every phase matched the independent comparison. Peak parent RSS reached
6.22 GiB and the closed store used 19.74 GiB. Total elapsed time including
comparisons and instrumentation was 3,093 seconds. The command-line changes
in `e6d14d6` left the benchmark and query implementations unchanged.

The two implementation edits each changed a million transitive fingerprints.
Each recompiled one unit, reran two tests and reproved one contract. The
test edit changed one fingerprint and ran one test. Both runs used the
same five snapshot digests and recorded the same execution and reuse counts.
Even for the single test edit, validating a full build and the full policy
took 93.65 seconds. This benchmark measures whole-program requests.

### Shared connection

The earlier `67fea09` run used a single SQLite connection. All five phases
matched the independent results, including every native object digest.

| Phase | Write | Load | C | V | C+V | Disabled C+V | Executed | Reused |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Cold | 27.16 | 5.60 | 2,333.63 | 200.61 | 2,534.25 | 187.90 | 3,999,988 | 1,000,002 |
| Warm | — | 12.68 | 260.49 | 223.29 | 483.79 | — | 0 | 4,999,990 |
| Leaf | 27.34 | 6.11 | 437.80 | 378.43 | 816.23 | 187.36 | 7 | 4,999,983 |
| Equivalent | 29.99 | 5.65 | 334.98 | 213.88 | 548.86 | 181.08 | 7 | 4,999,983 |
| Test only | 28.20 | 5.60 | 214.46 | 137.62 | 352.09 | 182.71 | 1 | 4,999,989 |

**Validation alone took longer than fresh execution on this earlier run.** The warm
pass spent 483.79 seconds validating and retrieving 4,999,990 query results.
The disabled pass on the same snapshot took 187.90 seconds. A separate
lookup-only pass took 224.29 seconds for 999,996 type checks. The store
finished at 19.71 GiB and peak parent RSS reached 6.07 GiB. Total elapsed
time including comparisons and instrumentation was 5,878 seconds.

These are individual trials on a shared machine with different workloads
running alongside them. Both overlapped with builds and VM tests during
cold compilation. The later warm run started after those builds finished.
The query engine and verifier also changed between revisions. The observed
timing difference cannot be attributed entirely to the read connections.
The [paired trials](#paired-cache-reader-trials) isolate the reader change
at a smaller scale.

## Reproduction

Build the release preset at the recorded revisions. Follow the [benchmark commands](README.md)
with the corresponding binary directories passed to `--bin`. The table renderer
`benchmarks/summarize.py` was added in `c3e246c` and reads the saved JSON Lines.
The report omits transport setup, worker memory, filesystem cache state and any
claim about other hardware. Measurements from older revisions describe those
specific binaries.

## Verification across process restarts with shared snapshots

Release build at `093c8a1`, four workers, one chain of 999,996 functions, two
tests and two verified contracts. The measurements include starting and exiting
each CLI process. A separate cache-disabled run checked every function and
matched all four evidence records and diagnostics. The cold verification
compiled only the two functions needed by the tests. This workload does not
measure full code generation or a million tests.

| Operation | Seconds | Query executions |
| --- | ---: | ---: |
| Create SQLite graph | 42.974 | 0 |
| First verification | 174.894 | 1,000,006 |
| Reopen and verify | 0.265 | 0 |
| Edit test, verify and commit, range of five | 0.372–0.384 | 1 each |
| Verify each edited graph in a new process | 0.261–0.266 | 0 each |
| Final cache-disabled verification | 18.566 | 1,000,016 |

Each edit carried forward 999,996 successful type checks. Only the edited test
ran. No solver or machine code generation ran during the edits. The initial
verification includes durable cache population. The disabled run bypasses it.
Use `python3 benchmarks/restart.py --nodes 1000000 --jobs 4 --edits 5` with
the release preset to reproduce the experiment.

## One million nodes with an object catalog

Release binaries from `6d5b9c9`, four workers and the same chain shape. This
trial includes a native object for every function. It uses two tests and two
contracts. Each row measures a separate CLI process including startup, disk
access and shutdown. Test and leaf edits include a verified commit. Query
counts include staging. The measurements describe a shared development host
during other builds. No OS page-cache reset was performed.

| Operation | Seconds | Queries executed | Compilations | Tests |
| --- | ---: | ---: | ---: | ---: |
| Seed the store | 48.537 | 0 | 0 | 0 |
| First verification | 177.405 | 1,000,006 | 2 | 2 |
| Reopen and verify | 0.266 | 0 | 0 | 0 |
| Compile remaining units, persist objects and catalog | 1,972.975 | 2,999,982 | 999,994 | 0 |
| Reopen and request all 999,996 object identities | 0.583 | 0 | 0 | 0 |
| Test-only commit, range of five | 0.246–0.265 | 1 each | 0 | 1 each |
| Verify each edited graph | 0.169–0.171 | 0 | 0 | 0 |
| Request all object identities after the test edits | 0.269 | 0 | 0 | 0 |
| Cache-disabled build after the test edits | 200.874 | 3,999,984 | 999,996 | 0 |
| Cache-disabled verification after the test edits | 12.489 | 1,000,016 | 3 | 2 |
| Change leaf behavior outside its contract domain | 0.282 | 7 | 1 | 2 |
| Request all object identities after the leaf change | 0.625 | 0 | 0 | 0 |
| Cache-disabled build after the leaf change | 194.627 | 3,999,984 | 999,996 | 0 |
| Reopen and verify the leaf change | 0.177 | 0 | 0 | 0 |
| Cache-disabled verification after the leaf change | 13.768 | 1,000,016 | 3 | 2 |

The warm build validates the packed catalog and returns the digest over ordered
object identities. It excludes fetching and rehashing every object body,
exporting files and linking. The leaf commit recompiled the changed unit in
the course of testing it. The next build carried 999,995 entries and validated
four query records for the remaining unit. Each independent build bypassed
the catalog and recomputed every object from the graph. The matching
object-set digests began with `2ed059ad2771` after the test edits and
`154c053401f3` after the leaf edit. Both independent verification runs
matched the snapshot, checked count, all four results and diagnostics.
Final store size was 20,114,919,424 bytes. Cold persistent writes dominated
the runtime. A fresh build with disabled caches avoids those writes.

Reproduce with the release preset at that commit and
`python3 benchmarks/restart.py --nodes 1000000 --jobs 4 --edits 5 --build`.

## Seven-function MCP application

Using release binaries at `c8cb601` with the [telemetry client](../examples/telemetry.py),
five runs in each mode produced the same semantic snapshot, beginning with
`655c1914a5ee`. Each trial included initialization, the transaction, all 19
release obligations, a compilation request, an invocation and commit. After
explicit verification the commit gate executed zero further queries.

| MCP mode | Request bytes | Response bytes | Request tokens | Response tokens |
| --- | ---: | ---: | ---: | ---: |
| Structured only | 16,138 | 6,964 | 5,582–5,612 | 2,807–2,813 |
| With text fallback | 16,138 | 13,831 | 5,577–5,607 | 5,485–5,497 |

The optional `--tokens` flag counts JSON-RPC lines using `o200k_base`.
Add `--text-fallback` for the second row. The range includes random transaction
handles. These counts describe the wire traffic and exclude any LLM's prompts,
reasoning or billing. In a separate maximum-size run, the native program and
the isolated worker both read 16,777,216 bytes of repeated `3,-1234\n` records.
Both reported 2,097,152 readings with a sum of −2,587,885,568.

## Persistent binary fixtures

The [fixture workload](README.md#binary-fixtures) used release binaries
targeting `arm64-apple-macosx14.0.0` at `-O2`. Both runs uploaded the same
four independent 16 MiB fixtures. Each seeded graph had one Adler-32
function, seven tests, one contract, four fixture descriptors and 256
chunks. The snapshot digest in both stores was
`0144feb119301a1a363f59186632a10f3db0adcfe0e945bf252d14d1cd1b3bd5`.
Three trials per binary used new CLI processes and the same store for
that binary. Each signed transfer contained 16 records and charged
67,177,041 bytes. Every warm verification and export reported zero
query executions.

| Fresh process | `640b628` elapsed ms | `e2e3010` elapsed ms | `640b628` peak MB | `e2e3010` peak MB |
| --- | ---: | ---: | ---: | ---: |
| Verify with cached evidence | 315.69–331.48 | 43.84–44.76 | 189.89–190.51 | 44.19–44.27 |
| Inspect eight observations | 379.07–393.90 | 41.13–42.15 | 257.31–257.79 | 44.07–44.15 |
| Export into a new directory | 433.69–461.72 | 180.04–255.76 | 257.52–258.18 | 78.25–78.27 |

MB here means 1,000,000 bytes. Peak RSS covers one CLI parent, excluding
workers. Each binary's final cache-disabled verification ran all seven
tests and matched its own earlier complete evidence. The two independent
fresh checks took 1.235 and 1.130 seconds respectively. The stage versions
changed between builds. Compare the graph identity across versions and
the evidence within a version. The first run used the fixture benchmark
before its measurement helper was moved to a shared module in `c8eea51`.

## Reviewing a batch without resending the program

The [reference benchmark](references.py) ran with the release server at
`43d049f` on this Mac using `o200k_base` and structured responses only.
Each batch built a chain of 16 functions and attached 16 tests. For each
pair the client used short names first, then repeated the experiment
with the same assigned UUIDs in a new store. The snapshots were identical
within every pair. The last function returned 16 on input 0 in all 56
sessions.

```sh
build/bench-venv/bin/python benchmarks/references.py --functions 16 --runs 7
```

Each column reports its own median over seven runs. Tokens are counted
on the JSON-RPC wire, including message framing. The total is the median
of the per-run sums. It can differ from the sum of the two medians.

| Exchange | ID spelling | Request bytes | Reply bytes | Request tokens | Reply tokens | Total tokens |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Batch with per-change rows | UUIDs | 6,332 | 4,875 | 2,652 | 2,362 | 5,012 |
| Batch with per-change rows | Names | 4,276 | 6,304 | 1,410 | 3,212 | 4,622 |
| Batch with summary | UUIDs | 6,352 | 401 | 2,661 | 135 | 2,798 |
| Batch with summary | Names | 4,296 | 1,830 | 1,414 | 989 | 2,404 |
| Preview and repeat | UUIDs | 12,755 | 6,018 | 5,369 | 2,782 | 8,153 |
| Preview and repeat | Names | 10,072 | 8,876 | 3,731 | 4,505 | 8,236 |
| Preview and stage by digest | UUIDs | 6,564 | 1,558 | 2,732 | 556 | 3,288 |
| Preview and stage by digest | Names | 4,508 | 2,987 | 1,509 | 1,411 | 2,916 |

A repeated named batch costs tokens on both legs because the server
returns a UUID map and the client sends it back. Staging by digest
avoids that repetition and omits the per-change rows. Both reviewed
paths requested one row of impact. These counts exclude setup, client
tool discovery, execution, verification, publication and teardown.

For comparison, five runs of [Demo F](../examples/agent.py) on the same
build included initialization and discovery of all 36 tools plus the
agent's edits, failed commit, repair, verification, execution and
publication. With structured results only, requests used 3,582 bytes
(1,386–1,439 tokens) and responses 37,619 bytes (11,270–11,380 tokens).
Including the text fallback gave 3,582 request bytes (1,373–1,428 tokens)
and 53,788 response bytes (17,182–17,360 tokens). This excludes initial
program creation and the independent final restart, as in the earlier
whole-session measurements.

## Choosing a tool catalog

Nine trials per row ran [Demo F](../examples/agent.py) at `9a22343` with
the release build on macOS ARM64. Each active session went from the MCP
initialize handshake and `tools/list` through a preview, denied commit,
repair, compile, execution and verified commit. Each returned 42 and
committed without query executions. The driver excluded graph creation and
the independent restart check. The default catalog exposed 36 methods.
The launcher selected 16 operations in the other two runs per trial,
including the required batch edits and verification tools.

| Tools | Result format | Request bytes | Reply bytes | Median request tokens | Median reply tokens | Reply token range |
| ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 36 | Structured and text | 3,582 | 54,227 | 1,399 | 17,286 | 17,166–17,680 |
| 36 | Structured only | 3,582 | 37,852 | 1,403 | 11,351 | 11,298–11,440 |
| 16 | Structured and text | 3,582 | 44,125 | 1,403 | 15,027 | 14,949–15,295 |
| 16 | Structured only | 3,582 | 27,750 | 1,403 | 8,998 | 8,992–9,120 |

The [benchmark](tokens.py) counted raw JSON-RPC lines using
`tiktoken` 0.14.0 with `o200k_base`. The process arguments choosing the
catalog are outside the messages. With structured-only replies, selection
removed 10,102 response bytes per session in this workload. Random IDs
make the token counts vary. These figures measure transport and schema
costs for one client, including a complete catalog fetch. A client that
already has the schemas will see a different cost.

## Compact coding loop

Three trials per row ran [Demo F](../examples/agent.py) with the local `dev`
build from the `85b52d5` checkout on macOS ARM64. Each run went from MCP
initialization and tool discovery through inspection, a rejected edit,
repair, verification and commit. All runs returned 42. The initial graph
setup and independent restart check are outside the measured session.
Commit reused prior query results without executing new queries.

| Tools | Result format | Successful verification reply | Median request tokens | Median response tokens | Median total tokens |
| ---: | --- | --- | ---: | ---: | ---: |
| 117 | Structured and text | Verbose | 1,358 | 52,939 | 54,321 |
| 117 | Structured only | Verbose | 1,367 | 43,198 | 44,565 |
| 16 | Structured and text | Verbose | 1,428 | 23,923 | 25,351 |
| 16 | Structured only | Verbose | 1,436 | 13,901 | 15,337 |
| 16 | Structured only | Default | 1,402 | 10,311 | 11,737 |

These are `o200k_base` counts of JSON-RPC messages. Each column has its
own median. In an instrumented run, the `tools/list` reply alone used
32,934 tokens for 117 tools and 3,826 for 16. The successful verbose
`graph.verify` reply used about 4,400 tokens. Its default reply used about
740. The full-to-compact reduction was 78%. Clients that defer schemas or
forward only one reply representation will have a smaller starting cost.

```sh
build/bench-venv/bin/python benchmarks/tokens.py --bin build/dev --runs 3 --compare-selection
build/bench-venv/bin/python benchmarks/references.py --bin build/dev --functions 16 --runs 3
```

The first command reproduces the four verbose configurations. The fifth
row used the same Demo F workflow with `verbose=True` omitted from the
successful `graph.verify` call. The reference benchmark gave the following
medians for the scoped preview and stage exchanges with named bindings.

| Exchange | Median request tokens | Median response tokens | Median total tokens |
| --- | ---: | ---: | ---: |
| Preview and resend the named batch | 3,741 | 4,574 | 8,315 |
| Preview and stage by review digest | 1,513 | 1,461 | 2,964 |

The catalog and verification savings mostly reduce text that could enter
the model's context. Staging by digest also reduces the work of generating
tool arguments if the model issues the calls. These scripted counts provide
a baseline for a [model usage trial](../docs/agents.md#move-routine-decisions-out-of-the-model-loop)
that includes reasoning, retries and review.

### Contract-guided repair

Five paired runs used the reversed-comparison fixture from
[the repair integration test](../tests/Integration/repair.py), with
structured replies, the `critical` policy and fresh stores. Each route
produced the same candidate snapshot, passed the commit gate and returned
5 on input 0. Both search routes also produced the same review digest.

| Route | Request tokens | Response tokens | Total tokens |
| --- | ---: | ---: | ---: |
| Direct search, preview and stage | 358 | 2,060 | 2,418 |
| Workflow search and stage | 239 | 398 | 637 |
| Direct replacement preview, stage and verify | 322 | 819 | 1,141 |
| Workflow replacement and stage | 252 | 395 | 647 |

Each column is a median of `o200k_base` wire counts. Search used 74% fewer
tokens and a supplied replacement used 43% fewer. The measurement starts
with the draft and expression already located. Tool discovery, optional
review detail retrieval, commit and execution are outside the measured
exchange. The benchmark drives both routes without invoking a model.

```sh
build/bench-venv/bin/python benchmarks/repair_tokens.py --bin build/dev --runs 5
```

## Previewing an edit after many compiled revisions

The [history workload](history.py) compiled successive versions of a function
adding a different integer each time. It then proposed a previously unseen
body. Each build used the same seeded database, with the reference build
first. We timed complete stdio requests to an open MCP session. The table
gives medians of five trials in milliseconds. Each validation count is for
one `graph.explain` call. Both builds used Release on the M4 Max described
above while other tests were running.

| Versions | Validations before | After | Preview before (ms) | After (ms) | Explain before (ms) | After (ms) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 585 | 25 | 3.747 | 0.765 | 3.353 | 0.548 |
| 16 | 4,369 | 49 | 20.334 | 1.206 | 20.438 | 0.753 |
| 32 | 33,825 | 97 | 202.765 | 2.666 | 206.135 | 1.938 |
| 64 | 266,305 | 193 | 1,531.933 | 4.218 | 1,533.965 | 3.517 |
| 128 | — | 385 | — | 9.426 | — | 8.865 |
| 256 | — | 769 | — | 13.959 | — | 13.536 |
| 512 | — | 1,537 | — | 28.936 | — | 28.649 |

In `01212c9`, each stale parent candidate could recheck the same missing
child. In `206b323`, the inspector remembers an exhausted lookup for one
traversal. The counts in this particular chain follow `1 + n + n² + n³`
and `1 + 3n` respectively. We only ran the new build above 64 versions.
The review and explanation agreed across builds after excluding counters.
Inspection ran zero query bodies. Compiling the proposed change on each
database then produced the same object rows as a cache-disabled build,
and both returned 42 for 43.

```sh
python3 benchmarks/history.py --bin build/release --reference /path/to/01212c9 --trials 5
python3 benchmarks/history.py --bin build/release --versions 128 256 512 --trials 5
```

For a paired run, both binaries need compatible query versions. To repeat
the table, use `206b323` for the candidate and the same LLVM configuration
for both builds.

## Program compile times during Phase D

On 19 December 2026 the `480e295` release build on the M4 Max gave
these medians across three runs with four jobs and default optimization.
Each graph has four obligations. Times in the first two columns of
measurements cover object generation or cache validation. The last
column includes write, reopen, compilation and verification.

| Chain nodes | Cold compile | Unchanged compile | After a leaf edit |
| ---: | ---: | ---: | ---: |
| 100 | 35.36 ms | 4.53 ms | 32.67 ms |
| 1,000 | 283.02 ms | 19.35 ms | 64.66 ms |
| 10,000 | 3,542.75 ms | 223.46 ms | 249.05 ms |

All 45 phases matched the cache-disabled baseline, with the cold
baseline also used for the identical warm snapshot. Warm runs executed
zero compilation and verification queries. Each edited leaf forced
exactly one function to recompile. No OS page caches were cleared.

```sh
for trial in 1 2 3
do
  python3 benchmarks/run.py --bin build/release --sizes 100 1000 10000 --shapes chain --jobs 4
done > build/phase-d.jsonl
python3 benchmarks/summarize.py build/phase-d.jsonl
```

A separate application trial used three new directories with the
[companion Rally sources](../docs/construction.md#rally-acceptance-application)
and matching locked package catalog. A first locked `graph.app_preview`
from an initialized MCP session under the tested policy took 6.46 s.
It compiled 330 units, ran 988 tests with 1,548 cases and issued 112
solver checks. The CLI then built the locked 141-unit executable with
the adapter manifest in 1.03 s. A new MCP session previewing the installed
project took 335 ms. A second CLI build took 1.02 s, including adapter
preparation and linking. Those warm operations ran zero compilations
of GraphC units, tests or solver checks. This application includes
native dependencies and 1,068 verification obligations. Its end-to-end
build time should be considered separately from the synthetic graph
compile times above.
