# RFC 0165 — Compact repair workflow

`graph.workflow` accepts `intent: "repair"` on an open draft. Supply `tx`,
the draft's semantic digest as `revision`, and a function UUID as `id`.
The named draft and its revision pin all reads. A changed draft revision
returns `conflict`. The method returns a regular `graphc.workflow/1`
response with a compact result tailored to the repair decision.

- With an empty or omitted `request`, try the bounded `graph.repair`
  search. The request can narrow the search by `expression_id` and override
  `attempts`, `candidates` and `edits` within the existing limits. Search
  uses the existing contracts and checks the candidate under launch policy.
  The ordinary batch preview must produce that exact candidate snapshot.
- A request with `expression_id` and `body` proposes a single replacement
  using the function revision in the pinned draft. The body is a GraphC
  expression of up to 32 KiB of JSON. The ordinary batch preview checks
  the edit with implementation authority, then verifies the candidate
  fork under launch policy. If verification fails, the client can still
  inspect or stage the previous review.
- Status `preview` includes `candidate`, `review` and verification work.
  Work distinguishes executed and reused queries and tests. When search
  needs help, the reply includes its status, search limit if reached, and
  the first concrete witness when available. With `graph.expressions`
  enabled, it includes the expression UUID and typed focus. It selects
  the supplied occurrence or the root of the function. Focus, witness and
  diagnostic projections each have a 1,536-byte limit. An oversized
  projection is identified by its `_omitted` field. The ordinary
  `graph.expressions`, `graph.repair` and verification tools expose the
  larger source and reports. An unsuccessfully verified replacement
  returns `failed` with a diagnostic when one is available.
- Supply `request: {"review":"<digest>"}` in place of `id` to inspect the
  retained changes and preview, with verification evidence, while the
  same pinned draft and review remain current. The detail page uses the
  `limit` from the preparation call. A newer successful preview replaces
  the retained review. Staging consumes it. Details disappear when the
  draft or session closes.

Composed operations respect the launcher selection. Search needs
`graph.repair`. Preview requires `graph.preview` and `graph.mutate`.
Verification of a supplied body requires `graph.verify`. The implementation
uses the launch configuration through the existing verification machinery.
Draft writes still require `graph.stage_review`, which replays the ordinary
batch, checks claims, and enforces the review digest. `graph.commit` checks
policy and the branch head before publication. Source application checks
such as `graph.app_test` and locked builds use their existing entry points.

The workflow adds an intent to the existing MCP schema. Review identities,
query keys, stored formats and the execution-worker boundary keep their
existing semantics. Cancellation and deadlines use request-local query
control. The [repair integration test](../../tests/Integration/repair.py)
compares warm results with fresh execution and exercises normal staging,
stale pins, denied mutations, and compact fallback diagnostics.
