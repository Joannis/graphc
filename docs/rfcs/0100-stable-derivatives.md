# RFC 0100 — Refreshing derivative entries across compatible edits

## Decision

`graph.differentiate` accepts a Boolean `stable` in the request from
[RFC 0086](0086-forward-differentiation.md) or
[RFC 0099](0099-reverse-ad.md). Default false is canonicalized away.
When enabled, derive a named UUID for the entry from a
`derivative/stable/1` digest of the source UUID and canonical transform
parameters. Only the last function in the acyclic emission order uses this
identity. A stable JVP publishes a separate root even if a gradient also
uses its original dual function. Other generated helpers keep their
content-derived names. Distinct modes and partial coordinates remain
independent.

Keep the `graphc.derivative/1` record envelope and include the new option
in its canonical request. Readers that predate stable publication reject
the unrecognized parameter. Exclude the option from the actual transform
query and artifact key. `check_derivative` revision 3 reconstructs the
target identity, manifest and generated revisions. A new revision at a
stable UUID invalidates implementation-dependent evidence normally.

## Editing

Run the same request on the draft after editing the source. When both
entry and manifest are absent, propose creations. When both exist, require
the prior publication to name that entry, source and exact request.
Check the full derivative signature before replacing an entry. Reject a
partial pair, occupied name, changed interface or different helper body.
Offer changes with `if_revision` on each replacement. Keep ordinary
metadata through graph edits. Recheck derivation in a scratch snapshot
before returning a proposal.

Stage the reviewed changes in the source transaction, including all
affected derivative publications, then verify and commit. Existing
permission, package and validation rules still apply. The verified draft
does not switch a running program. [Live reload](0090-live.md) requires
its own generation check and review.

`api.derivative_refresh` exercises collisions, stale revisions, source
reversion, shared duals, same-draft updates of three modes, live state
handoff and cache bypass.
