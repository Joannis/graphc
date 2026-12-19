# RFC 0111 — Concurrent commits and retries over typed GraphC handlers

## Decision

Add `graph.verify_transactions` and the tracked `verify_transactions`
query at version 1. Its statement is an initial state, an ordered array of
one to eight requests and a schedule model. Use the same pure discrete
`(Request, State) -> State` or `(Request, State) -> {action, state}`
interface as temporal verification. The graph itself computes tentative
effects and replies. Reuse the checked closure and `finite_step` queries.
Each workload position denotes an independent intent. Optional nonnegative
client numbers require an acknowledgment before a later request from that
client. Default clients are all distinct.

Explore begin, commit and acknowledgment separately by breadth-first
search. A begin evaluates the actual graph on a snapshot. Serial isolation
excludes other writers until commit. Optimistic isolation aborts on a
changed epoch. Advance the epoch on every state change, including one
that restores an older value. Blind isolation permits overlapping writes
without validation. Atomic commit is the linearization point. Compare
the entire proposed state and action to executing the sequential handler
or an independent specification on the current durable state. An identical
deterministic computation on the same epoch can reuse its result.

An explicit rollback interrupts one running attempt. Reply loss interrupts
a committed attempt. A crash discards all tentative writes and outstanding
replies while retaining the last committed state. Retry the original
request. The model remembers which operations committed and their first
actions even when the reply was lost. A repeated commit must preserve
the current state. By default it also returns the original action.
A typed `retry` predicate can replace action equality, for instance when
a stale revision returns conflict. It cannot waive state preservation.
Check `invariant` initially and on every commit. Check `transition` on
first commits and optionally require an instance of `covers`.

The model assumes atomic durable commits, whole-state writes, a
deterministic handler and a bounded client retry policy. It does not
verify storage internals, thread scheduling, network transport, arbitrary
workloads or adapter implementations. Use crash-consistency analysis for
explicit media plans. Finite budgets limit faults to four and attempts
to eight per intent. Defaults are one fault and four attempts. Require
all maximal schedules to acknowledge every intent unless
`require_completion` is false. At least one successful schedule is always
necessary. Search and evaluation limits yield a nonreusable unknown.
Return the shortest encountered violation with replayable workload
indices, snapshots, expected and actual effects, and trace pagination.

## Trust and review

The check can be required by `graphc.policy/2` and named checked
application behavior rules. Reject unresolved implementation selections
on either side and require the reviewed transitive specification pin
when one is used. Detached failures carry a counterexample up to 32 KiB,
or the witness size and evidence identity. Policy gates still require
a reusable proof. Transaction evidence binds the exact workload, handler,
reference, statement and executable closure. No policy waiver is implied
by a successful example.

## Acceptance

`api.transactions` checks lost updates, ABA-safe epoch checks, retries,
conflicts, guard failures, same-client order, side conditions, exhaustion,
worker replay, reference edits, and warm versus uncached verification.
The local Rally example binds a revision and a score in a SQLite
transaction. It checks an inductive revision and score invariant, two
competing updates with an interruption, and call-order and parameter
claims over arbitrary inline SQLite replies. An anomalous bind reply of
100 exposed a missing guard in the local package. A replay now rejects
it before reading a column. Live adapter and browser tests separately
check concurrent forms, old revisions, migrations, restarts and contention.
