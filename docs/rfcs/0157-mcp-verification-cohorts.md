# RFC 0157 — Coalesce overlapping verification on an immutable snapshot

Adjacent MCP requests on one stdio connection can ask for the same
whole-graph verification before the first returns. On a committed graph with
192 release obligations, eight overlapping calls validated the same cache
entries 3,592 times despite executing zero semantic queries.

The ordered worker can share one successful report among adjacent requests that
arrived before that report was computed. Admission requires identical exact
arguments and an already present snapshot pin. Launch policy, grants, toolchain
and runtime options are fixed for the session. Only persistent-cache sessions
without capability grants are eligible. Branches, drafts, targeted and module
views, per-request deadlines, and negotiated MCP Tasks take the normal path.
Automatic mutation testing must be switched off by the launcher or by setting
`mutation_testing: false` on the request. Mutation reports describe the work
performed for each verification request.

A cohort retains at most one report up to 256 KiB. It closes when verification
finishes and does not serve later requests. A result is eligible only when it
succeeds on a snapshot without declared external capabilities, replay, or
function effects. Followers re-run verification when a result cannot be shared.
Each request retains its queue entry, cancellation, rate check, and reply ID.

The first report contains the actual verification and cache statistics. Each
follower carries identical evidence and reports zero local work, an empty
verbose query-statistics map, and `stats.coalesced_verification = 1`. Graph
verification, cache identity, and publication policy use their existing paths.
There is no coordination across server connections or processes.

Run `python3 benchmarks/verification_cohorts.py --bin build/dev --expect cohort`
to compare evidence with cache-disabled execution, measure validation work, and
exercise independent requests, cancellation, and effectful graphs.
