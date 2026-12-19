# RFC 0103 — Eligibility of executable inputs to semantic analyses

## Decision

An analysis artifact identifies a question about a particular typed program.
Separately, a selected, specialized, optimized or differentiated function
must still meet its resolution conditions in the requested view. For example,
a profile can select a body from a different function. The candidate's
semantics can remain unchanged when the profiled baseline changes. The old
profile can no longer authorize that selection.

Keep the analysis query identity independent from eligibility. On direct
requests enforce the same reachable resolution checks as compilation,
including on a cache hit. Traverse ordinary calls and transformation origins
in the requested snapshot or draft. Where a model takes other programs as
parameters, check those roots independently.

| Request | Roots |
| --- | --- |
| `graph.validate_translation` | source and optional replacement on the requested target |
| `graph.discover_invariants` | source, including the subject edge of a contract |
| `graph.information_flow` | entry |
| `graph.verify_temporal` | transition |
| `graph.verify_distributed` | handler, specification and optional observer |
| `graph.verify_crash_consistency` | writer, specification, observer and optional recovery |

Return the relevant resolution manifests by role in `resolutions`. Use
`source` for the main root and the corresponding request field for each
additional root. Omit empty lists except for translation's existing
response. A stale input fails the request even when the underlying proof
is unchanged. An unrelated expired selection leaves that proof usable.
There is no change to cached analytical artifacts. Whole-snapshot
[publication](0102-analysis-policy.md) already checks all manifests.

Adequacy concerns a relation independently of implementation selection.
Detached certificate checking concerns a specific pinned theorem and its
included bodies. Neither check can authorize execution of the selected
implementation. They retain their separate trust boundaries.

[Profile regressions](../../tests/Integration/pgo.py) exercise a selected
entry in all model roles before and after the profiled source changes,
including through helper functions, with fresh and reused evidence.
[Semantic generics](../../tests/Integration/specializations.py) covers
an expired algebraic law in a draft.
