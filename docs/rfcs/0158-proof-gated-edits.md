# RFC 0158 — Prove draft edits before staging

Operators can launch `graph-mcp --proof-gated-edits` to require attached
contracts and proof requests to pass before a semantic edit enters a draft.
`graph.describe` with topic `policy` reports this as `proof_gated_edits`.
The default session keeps the existing workflow, where drafts can hold
unfinished edits and publication checks their obligations.

The session checks the candidate on the same private fork it would stage.
After normal authorization and staged validation, it checks contracts and
proof requests in the candidate using the ordinary verifier and the launcher's
solver limits. It asks for every attached proof on a semantic change because
its input can change through a callee, a type, or another transitive read.
The query engine validates cached evidence against the exact candidate and
solver settings. Cache-disabled sessions evaluate the proof queries afresh.
Metadata-only changes with the same semantic snapshot have no proof work.

The gate covers individual edits, batches, reviewed edits, extraction,
merges and refactorings, including those requested with `verify: false`.
Package staging, reviewed merges and refactorings reuse full verification
when they have already checked the candidate. A compact repair preview
still replays through the gate at staging. `graph.preview` remains a
structural review.
The new gate checks proofs only. The full publication policy, tests and
analysis checks run at commit. A function without an attached contract
acquires no guarantee from this gate.

The first unproved obligation rejects the entire candidate. The tool reports
`ok: false`, `staged: false`, the retained draft's `snapshot`, and the rejected
`candidate` digest. `proof_gate.failure` carries the normal evidence status,
obligation, subject and reason or counterexample, or an obligation and
diagnostic if evaluation could not produce evidence. In particular,
symbolic expansion overflow uses `unsupported` with the verifier's limit
diagnostic, and a solver budget failure reports `unknown` or `timeout`.
The session retains the draft and any review. A successful gate adds
`proof_gate.checked` and `proof_gate.stats`, where `checked` counts examined
obligations and `solver_checks` counts actual solver invocations.

Bounds already enforced by the verifier cap symbolic expansion and each
solver check. The staging loop observes request cancellation and the MCP
deadline between obligations and before replacing the draft. An in-progress
obligation may finish under the launcher's solver limits. A rejected or
cancelled edit can leave reusable evidence in the query cache. The branch
head and draft are unchanged.

A solver budget remains a limit on work. Small source expressions can expand
into large formulas, and formulas within the expansion limit can still
exhaust the search budget. For nested expansions, use a proved loop
invariant or a separately proved helper with a checked contract. Existing
obligations and authorization rules apply to the replacement.
