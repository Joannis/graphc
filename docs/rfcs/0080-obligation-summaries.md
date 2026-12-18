# RFC 0080 — Incremental application obligation checks

## Decision

Reuse [application obligation](0072-application-obligations.md) analysis
at typed function boundaries, including calls to installed packages.
Keep the existing checker and query engine. Each application review,
resolution replay and native link still checks its effective policy,
pins, entry result and terminal state. Native lifetime checks, tests,
operator approval and formal proofs remain separate requirements.

Two version 1 queries use the existing tracked cache.

* `obligation_shape` reads the typed body and each child's shape. Count
  expanded expression visits at every site and take the maximum nested
  depth. Reject recursion, more than 100000 visits or depth above 192.
  This check is independent of the flow result. A larger implementation
  can change the work estimate while preserving downstream summaries.
* `obligation_summary` reads the typed body and invokes the same query on
  its direct callees. Its parameters contain argument marks and aliases,
  control labels, relevant input labels, all live tickets and pending
  results, and the declared operations with their prior usage and retry
  keys. A caller cannot hide a loan, transaction, lock, pending check or
  capacity constraint by moving a call into a helper.

## Transfer

Assign dense names in a fixed traversal of observable values. Reserve
zero for absence and the maximum unsigned identity for conflicting retry
keys at a branch. Preserve aliases between arguments, tickets, parents,
conditional transitions and keys. Bind each returned name to its prior
identity or a fresh caller identity. Reusing the same acquisition summary
twice always allocates two distinct ticket identities.

Return the result fact, remaining live and pending state, updated usage
of the declared operations, peak occupancy, acquisition sites and
incremental time and native call costs. Check aggregate costs on every
return, including cache hits. Keep caller-only operation usage and the
whole-application deadline outside the child. Validate rule syntax,
role and capacity consistency, timeout completeness and output labels at
the entry boundary on every check.

A changed helper rechecks its transfer. Equal outputs permit dependent
reuse after validating the complete query trace. Success proves compliance
with the supplied rules, subject to their existing trust assumptions.
It gives no authority to open resources or run adapters. No graph, lock,
resolution, report digest or evidence exchange format changes.

## Diagnostics and limits

Keep the original whole-program walk for `--no-cache`, for a wide
function whose nested query parameters exceed 1 MiB and for reporting
failures. A failed transfer is never cached. Replay from the original
arguments to recover the first failing path, source location, ticket
numbers and both sides of a failed join. A cache integrity error is fatal.
Report `obligation_summary_executions`, `obligation_summary_reused` and
`obligation_walks` separately from the semantic result. In-memory hits
remain distinct from persistent reuse. Verification work includes size
and summary executions and direct walks.
