# RFC 0162 — Per-function engineering budgets

`graphc.policy/3` extends the operator policy with `budgets`, an array of 1–8
`graphc.engineering-budget/1` documents. Formats 1 and 2 retain their existing
encoding and policy identities. A budget contains the `id` of a function,
`mode` (`required` or `advisory`), and an optional sorted `allowed_effects`
array. The effect vocabulary contains `input`, `memory` and `output` and
names external capabilities as `external:<name>`. When supplied, omission
of an effect forbids it. Type checking validates the declarations across
calls before the effect check. Host resources are never granted by a budget.

A measured budget also supplies `environment` from an inspection of the same
function and `workload` with `rows` (1–32 concrete argument arrays), optional
`input` bytes in the ordinary GraphC input format, and `samples` (2–9).
The canonical input is bounded to 128 KiB per contract. The environment pins
processor, logical CPU count, target, compiler, optimization level, runtime,
and timing scope.
The report binds the resolved function and its transitive dependencies,
workload, complete rule, environment and snapshot. An environment mismatch
produces `stale` evidence. A failed operation or unsupported measurement
produces `unknown`. A required rule must pass all its metrics.

`limits` defines upper bounds `peak_arena_bytes`, `arena_allocations`, and
`latency_ns`; `throughput_bytes_per_s` is a lower bound. Arena samples report
the maximum for any fresh case and accounting covers GraphC arena reservation.
Timing uses the upper median per-case latency of fresh worker batches and
includes worker setup, linking, IPC and validation. A warm-up primes compiler
queries when caching is enabled. A cache-disabled evaluation also measures
compilation, so those timings use a different environment pin. Throughput
divides immutable fixture bytes supplied to the batch by elapsed time. A workload without input has no byte-throughput measurement. A
`deterministic: true` limit requires identical return values and output bytes
from each repeated batch. This is observed repeatability on declared data.
None of these observations provide asymptotic or whole-host limits.

An optional `tolerance_percent` from 0 to 25 defines an inconclusive band
around timing bounds. At the permitted side of a bound the full band must
clear the threshold. On the other side evidence reports failure. Arena bounds
and output comparison use exact counters and bytes.

`graph.budget` inspects the environment and evaluates a proposed `request`, or
shows the operator's rules for the selected function. Proposals grant no
approval. Whole-snapshot verification, commit, locked builds and release
planning enforce the operator's rules. Scoped verification remains scoped.
Release planning checks the current verdict and binds the rule and exact
semantic inputs independently of timing jitter. Each empirical evaluation
runs again at the policy boundary. A read-only cache provides no substitute for
measurement. Engineering observations use `graphc.engineering-evidence/1` and
are never persisted as reusable query results. Older clients may ignore the
additive report fields. Removing budgets from an operator document is an
operator policy change. Graph storage needs no migration for this format.
