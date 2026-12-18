# RFC 0076 — Inspect competing obligations in drafts

## Decision

Keep checking [application obligations](0072-application-obligations.md)
when a structurally valid draft has failing evidence. An earlier test
can describe old behavior while the agent is editing a branch. Return
both the verification failure and any semantic diagnostic in
`graph.app_obligations` and `graphc obligations`. Preserve `ok: false`,
`written: false`, the verification counters and the failed evidence.
Structural errors still stop inspection. Installation, test, build and
execution retain all verification requirements.

A failed control-flow join can leave outstanding work in either arm.
Report the outstanding tickets and results from both arms with
`branch` set to `then` or `else`. A shared ticket can appear in both
alternatives. Do not combine them into one live path or sum their counts.

When a task holds an exclusive loan or an operation has an undecided
transition, set `waiting_for` on its owner. The field identifies another
ticket in that path's report. Leave `discharge` empty until the dependency
is resolved. A result carrying a transition requires a branch. Its
`transition` gives the owner's ticket and the success and failure states.
A plain result can still be checked or propagated.

## Compatibility

These diagnostic fields are additive. Ticket identifiers are local to
one analysis. The checker recomputes them on every inspection. No
acceptance rule, stored contract, resolution, query key, grant or worker
format changes. Compare a warm failed inspection with a cache-disabled
one, including the diagnostic, outstanding work and failed fixture.
Test both branch orders, an unresolved transition and a borrowed owner.
