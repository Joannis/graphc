# GraphC agent workflows validation

The integration starts at `85b52d5de4cbd59bb8d1c5017239297374d1ee89` and
includes the reviewed Studio commits `3cd1d85` and `049a139` once. The
existing Studio file-import work remains in its separate checkout. The
integration owner used the local `feature/graphc-agent-workflows` branch.
All implementation commits use the repository's existing SSH signing settings.

Validation used a Mac16,6 with Apple M4 Max, 16 logical CPUs and 48 GiB RAM.
The host ran macOS 27.0.1 arm64, Apple Clang 21.0.0, upstream LLVM and MLIR
22.1.8, CMake 4.2.3, Python 3.14.7 and Node 26.13.1. The native reference
used rustc 1.93.1. GraphC's macOS execution boundary uses separate processes
and resource limits. Linux's worker syscall filter is platform-specific.

## Acceptance matrix

| Stream | Implemented and exercised | Limit or unmeasured result |
| --- | --- | --- |
| 1. Intent-driven MCP | All nine workflow intents are advertised. The end-to-end stdio test exercises typed discovery, specification, preview, modification, verification, release planning, optimization and impact. Normal tools continue to stage and commit with the configured policy. | Authored behavior requires an explicit typed proposal when there is no compatible capability. |
| 2. Capability reuse | The Base64 fixture reuses a byte-buffer encoder and rejects the URL-safe alphabet. A second threshold capability uses the same path. Installed semantic-library tests exercise checked matching, explicit disambiguation and typed requirements. Package previews use the launcher-approved offline catalog and normal lock transactions. | The known-answer route supports fixture-level evidence. Universal properties require checked contracts. |
| 3. Progressive verification | Structural, affected, integration, adversarial and release stages bind the exact revision and report fresh work and reuse separately. Dev and sanitizer tests cover cancellation, worker crash and recovery, stale release denial, warm/fresh checks and deterministic static archive reuse. | Fresh affected checks had a 61.1 ms median in the stage benchmark. Persistent ORC worker templates and caching executable link steps remain open. |
| 4. Context budget | The 1,500-unit end-to-end request accounted for 1,378 units including the conservative MCP envelope. Context orders mandatory constraints first, paginates on one connection and rejects changed or altered cursors. | This runtime uses the byte-count fallback tokenizer. Oversized mandatory rows advertise the remaining constraint and need a larger page or their direct graph tool. |
| 5. Agent coordination | Branch-scoped fenced claims cover acquisition, renewal, expiry, process death, retry and stale writes. Reviewed merges pin dependencies, source head and target draft. Graph work grouping and contention were exercised with 1, 2, 4 and 8 independent clients. | The claim regression measures contention only. Coordinated eight-agent delivery efficiency was unmeasured. |
| 6. Engineering budgets | Required and advisory rules cover arena high-water bytes, arena allocations, latency, throughput, observed determinism and allowed effects. Missing, stale or unknown required results block the ordinary gate. The pinned 65,536-byte Base64 workload passed its local throughput requirement. | Whole-process memory and arbitrary native allocation counters remain unsupported. Timed budgets are hardware- and workload-specific. |
| 7. Optimization experiments | The launcher enables a separate journal with one active advance per journal. The implementation fences claims and outcomes, survives restart, accepts pause/cancel and distinguishes equivalent faster, slower, incorrect and inconclusive candidates. Accepted graph changes still need review. | Experiments advance through explicit bounded calls. The MCP queue gives foreground requests priority before an advance starts. There is no unattended optimizer or cross-journal scheduler. |
| 8. Studio | The reviewed implementation displays Base64 output, graph impact, a deliberately failed engineering budget, baseline/candidate measurements, the failed check and on-demand pseudocode. The Inspector shows active function ownership. Browser coverage exercises keyboard navigation, stale versions, disconnected presentation and concurrent tab routing. | Measurement views report observations under their selected workload. |

The offline end-to-end test passed with network access denied by macOS
Sandbox. It builds a disposable graph from the repository's
approved Base64 fixture. The native program executes in GraphC's worker or as
a standalone artifact. Python drives tests and Studio and supplies an
independent test oracle. The standalone GraphC executable contains the
compiled GraphC implementation.

## Reproduce

```sh
cmake --preset dev \
  -DLLVM_DIR=/opt/homebrew/opt/llvm@22/lib/cmake/llvm \
  -DMLIR_DIR=/opt/homebrew/opt/llvm@22/lib/cmake/mlir
cmake --build --preset dev
ctest --preset dev --output-on-failure -j 6

export PATH="$PWD/build/dev:$PATH"
python3 tests/Integration/agent_workflows.py --bin build/dev --db /tmp/graphc-workflows.sqlite
/usr/bin/sandbox-exec -p '(version 1) (allow default) (deny network*)' \
  python3 tests/Integration/agent_workflows.py --bin build/dev
python3 studio/test_studio.py
node studio/test_ui.cjs

cmake --preset sanitize -B build/sanitize-stackfix \
  -DLLVM_DIR=/opt/homebrew/opt/llvm@22/lib/cmake/llvm \
  -DMLIR_DIR=/opt/homebrew/opt/llvm@22/lib/cmake/mlir
cmake --build build/sanitize-stackfix --parallel 4
ctest --test-dir build/sanitize-stackfix --output-on-failure -j 4
```

Studio DOM and real-browser checks used locally installed jsdom, Playwright
and Google Chrome. The browser test takes the disposable database, a policy
copy with its latency limit set deliberately to zero, and an output path.
The [Studio README](../studio/README.md) lists the browser command.

The dev baseline passed 617 tests in 369 seconds. The integrated dev suite
passed 620 tests in 590 seconds. The post-fix sanitizer suite passed all
618 tests in 847 seconds, including the offline workflow slice and
engineering regressions. The initial macOS sanitizer suite exposed a
reproducible baseline MCP stack overflow and a race in task cancellation.
The final run contains both fixes. The Studio Python suite passed eight
tests, and the DOM and real-browser runs passed. Checked-application
integration exercises `graph.app_obligations`, `graph.app_test` and locked
builds.

## Benchmarks

The historical `GraphC-Rust-Base64-v2.zip` was unavailable locally. The
new independent corpus contains 396 distinct positive CLI inputs for both
implementations. The oversized-input result is counted separately. The
GraphC release fixture has 16 internal release obligations and 10 tests.
These are different populations from the historical 452 checks and the
Rust test driver's grouping.

```sh
rustc -C opt-level=3 -C strip=symbols benchmarks/base64_reference.rs -o /tmp/graphc-rust-base64
GRAPHC_SAMPLE_AGGREGATE_RSS=1 python3 benchmarks/agent_workflows.py \
  --bin build/dev --rust /tmp/graphc-rust-base64 --samples 5
python3 benchmarks/verification_stages.py --bin build/dev --samples 5
python3 benchmarks/engineering_base64.py --bin build/dev --minimum-throughput 1000000
python3 benchmarks/engineering_experiments.py --bin build/dev
python3 benchmarks/autonomous_agent_trials.py --bin build/dev \
  --model qwen3:4b-instruct --rust-image rust:1.93.1-slim-bookworm \
  --agents 1 2 4 8 --repetitions 2 --attempts 1 --output-tokens 512 --seconds 35
```

Run the first command against the binaries from each worktree on the same
host to reproduce the baseline comparison. The Rust image must already be
installed. The trial harness requires local Ollama weights and runs Rust
submissions in network-disabled resource-limited containers. The harness pins
the GraphC binaries and logs the model and image digests, model counters
where the backend exposes them, MCP definition and wire bytes, retries,
reviewer decisions, time and failures. Candidate authors work independently.
The GraphC compiler runs natively and Rust compilation runs in a VM-backed
container on this Mac, so compiler latency includes different isolation costs.

### Native Base64 and verification

Five samples per configuration ran back-to-back after the test suites and
developer trials finished. The upper observation serves as the empirical
p95 for five samples. The raw rows include timing, CPU time for standalone
commands, single-process peak RSS, sampled process-tree aggregate RSS for
authoring, binary sizes, test executions, reuse, and link counts. The
bundle retains the separate run taken under concurrent validation load.

| Phase | Baseline median / p95 | Integrated median / p95 |
| --- | ---: | ---: |
| Cold GraphC commit with release checking | 800.4 / 814.4 ms | 824.5 / 839.3 ms |
| Unchanged verification | 9.1 / 9.4 ms | 9.3 / 9.8 ms |
| Implementation edit | 559.7 / 594.1 ms | 564.6 / 585.4 ms |
| Added test | 27.1 / 28.0 ms | 27.5 / 28.5 ms |
| Merge | 42.5 / 42.9 ms | 42.4 / 44.7 ms |
| Native export | 113.0 / 120.0 ms | 115.4 / 120.8 ms |
| GraphC executable, 8 MiB | 100.7 / 106.8 ms | 104.0 / 106.6 ms |
| Rust executable, 8 MiB | 82.2 / 83.5 ms | 82.3 / 90.0 ms |
| Peak authoring process-tree RSS, sampled | 120.3 / 127.9 MB | 137.5 / 143.5 MB |

Both native executables passed all 396 cases in each run and rejected the
oversized input. The integrated comparison placed GraphC about 26% above
Rust's median elapsed time on the 8 MiB workload, missing the requested
10% interval in that observation. The GraphC stripped executable was
34,776 bytes and the Rust reference was 353,584 bytes. These are measurements
of this native target, profile and reference program.

Cold release authoring executed 10 tests and linked 10 workers. Unchanged
verification ran zero tests and linked zero workers. An implementation edit
reran eight affected tests. Adding a test executed one. The measured merge
reused the checks without executing tests. Repeating a static archive
export reused its archive payload. Repeating an executable export still
linked once.

The five-sample verification stage probe observed a fresh structural median
of 1.21 ms, warm affected checks at 3.35 ms, fresh affected checks at 61.07 ms,
and warm integration at 3.03 ms. These timings describe the selected small
graph and host workload.

### Engineering and developer observations

On the pinned Base64 engineering workload, seven samples yielded a median
26,401,916 ns for 65,536 bytes, or 2,482,244 bytes/s. The required local
minimum was 1,000,000 bytes/s with a 15% tolerance. The sample includes worker
roundtrip costs. The repeated budget measurement executed zero graph tests,
reused 28 queries and linked eight fresh workers including the warmup.

The controlled experiment measured two equivalent candidates and kept both
outcomes. Replacing a 64-step fold with an identity was proposed after two
improving windows. The reverse was declined after it was slower. These
proposals and measurements leave the accepted program unchanged.

For the initial 4B one-author probe, the Base64 reuse author generated
8 output tokens and the reviewer generated 6. The telemetry reuse author
generated 7 and the reviewer generated 6. Both passed 13 held-out inputs.
Those counts exclude prompts and MCP traffic.

The matched run used local Qwen3 4B Instruct weights and randomized two
repetitions of each workload, track, language and 1-, 2-, 4- or 8-author
setting. Every arm used one attempt per author, a 512-token generation
limit, a 4,096-token context and a 35-second wall-clock budget. There
were 64 arms and 240 candidate authors across both languages.

| Track | Accepted arms | Median time to accepted build | Counted developer input/output tokens | Counted reviewer input/output tokens |
| --- | ---: | ---: | ---: | ---: |
| GraphC reuse | 16 / 16 | 1.909 s | 10,440 / 450 | 4,560 / 360 |
| Rust reuse | 15 / 16 | 1.055 s | 10,380 / 450 | 3,960 / 312 |
| GraphC scratch | 0 / 16 | — | 18,339 / 25,935 | 0 / 0 |
| Rust scratch | 0 / 16 | — | 10,548 / 18,989 | 0 / 0 |

Counts use the model backend counters for completed calls. The backend
did not return counts for timed-out calls or cached prompt tokens. Scripted
MCP definitions and replies are logged separately as wire bytes. Candidate
authors did not consume those schemas or replies directly. Scratch
submissions exhausted the generation budget, failed typed parsing or
failed the sandboxed Rust build. One Rust reuse arm timed out. The
measured arm outcomes did not establish the proposed 80% token reduction
or 5× accepted-delivery speedup. Coordinated 8-agent efficiency remains
unmeasured because authors proposed independent alternatives.

## Independent review and rollback

Independent review examined cursor integrity, the difference between
structural and proved matches, deadline attribution, release strength,
failed Studio commits, stale presentation acknowledgement, coordination
fencing, and experiment journal integrity and admission. The regressions
exercise those boundaries. Remaining limitations are in the acceptance
matrix and measured results.

[The upgrade guide](upgrade.md) covers GraphC store schema 8. Retain the
pre-upgrade database for rollback. The coordination tables are additive;
an older binary rejects the newer schema, so restore the backup or migrate
graph data with the supported archive workflow. Engineering policies use
`graphc.policy/3`. Preserve the experiment journal if its observations
are needed. The experiment and context identities are versioned and
grant no authority to deploy.

The raw validation bundle contains the baseline and integrated native
Base64 JSONL runs under both load conditions, the
two stage benchmark reports, engineering and experiment timings, the
contention trace, local developer trials, CTest logs and Studio captures.
The reference benchmark retains the deliberately failing oversized case
with its exit status in the raw rows.

## Local integration commits

- `3cd1d85` and `049a139` bring in the reviewed Studio implementation.
- `5a74d02` adds the workflow API, verification, claims, budgets and experiments.
- `74fd50e` presents revision-bound workflow evidence in Studio.
- `f3251e8` adds the reproducible local benchmarks.
- `1d85463` bounds context response framing.
- `c2a8dfa` distinguishes isolated Rust compilation and runtime failures.
- `aaf0831` shows Studio assignments and on-demand pseudocode.
