# RFC 0118 — Continuous verified optimization

## Feedback cycle

`graph.tune` consumes two to four windows of inputs and the existing
`graph.profile` measurement options. An explicit cycle profiles pure code
in supervised workers. Replaying a list of profiles skips measurement and
checks the selected derivation for each window. There is no background job
or implicit change to an existing build. A fresh observation or explicit
rollback is a proposed transition for review and commit.

Selection reuses RFC 0089. For latency, every window must select the same
source or specialization under its requested minimum gain against the
baseline. For hot-path specialization, the formal argument and value must
agree. Counts, timestamps and frequencies can vary. A split decision
keeps the existing valid entry (or initial source) and issues no changes.
A claimed timing, whether measured or supplied, is empirical and can be
manipulated. It is never a guarantee or an input to equivalence.

## Stable binding

One deterministic tuned function and one protected `graphc.optimization/2`
environment record per source. Reconstruct the function at the same identity
for every winning row. Require identical derived bodies. Preserve the baseline
as an independent implementation. Carry direct source tests and ordinary
assumption-free contracts to fresh check identities for the tuned entry.
Preserve existing validation nodes. Re-establish whole-domain equivalence
on the actual stable identity, bind its compiled closure, and verify all
checks under launch policy. Fail closed on an unknown result.

The manifest records source, winner, entry, windows, decision policy,
environment, baseline, winner and entry binding digests, proof, epoch and
previous manifest revision. Subsequent requests pin `if_revision`. Record
an epoch for a changed observation even if no compiled body changes.
Identical replay leaves an unchanged snapshot alone. The epoch and previous
digest are review history, not authentication. Commit and branch history
remain authoritative. A rollback is an explicit new epoch restoring the
bound baseline without measurements. Recheck equivalence and policy.
Refuse rollback when the baseline or environment has changed.

## Reuse and rejection

Extend the existing optimization query family to version 2. Version 1
manifests remain readable. Require package semantics 19 for the new record.
The same resolution preflight, including source traversal, applies to
analysis, execution, compilation, components and commit. Check the original
source, winner and entry object bindings, reconstruct the derived body and
check its actual equivalence proof. Losing alternatives have no authority
over the selected body. Their later edits need not invalidate it.
Profiles stay bound to the native target, processor, semantics and worker.
Never use a CPU observation to approve a different backend.

[Tests](../../tests/Integration/tuning.py) cover measured windows, a wrong
implementation agreeing on every training input, recorded observations
with controlled medians, split decisions, stale submissions, independent
binding invalidation, a metadata-only refresh, rollback, cold verification,
warm replay and hot and cold execution.
