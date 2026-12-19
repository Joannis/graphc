# RFC 0138 — Require independent translation evidence for every reachable CPU entry

## Decision

Revision 10 of `graph.validate_translation` accepts
`request:{"stage":"program"}` for one function. Compute the set of
reachable functions from tracked typed calls. Retain the existing bounds
of 256 functions and 16 MiB of typed program. Run the existing
[backend proof](0127-object-validation.md) independently for every
member, including private helpers and task targets. Require reusable
unrestricted proofs before approving a program. No candidate or entry
restriction may apply to this stage.

A callee that works on a caller's restricted inputs may still fail when
invoked on its own. Count each function only for its own full-domain
proof. A recursive edge terminates the inventory walk without supplying
any induction hypothesis. For a task group check both the ordinary target
entries and the [framed entries](0137-task-validation.md) and schedule.

## Evidence and limits

Pin the sorted set of typed module identities with
`translation-program/1`. Every row includes the function identity, status
and the exact backend evidence reference, plus failure stage and reason
where available. Group the gaps by cause and count distinct functions.
Order unresolved entries before proven ones and sort by UUID within each
class. The agent can inspect bounded pages with `limit` and `offset`
without changing the query identity. Page boundaries never limit the
actual check. A non-reusable answer can be recomputed on a later page.
Inspect its artifact identity to recognize a changed answer.

The union of the observed object pins must be consistent and include
every entry. Keep the aggregate object list only on complete success.
A policy requires an exact match to the selected objects, including
the scheduler descriptor if applicable. Changing one body invalidates
the affected callers while independent checks survive. A restriction on
a different graph has no effect on a resolved program. Solver exhaustion
remains non-reusable. No claim follows for a target other than the one
checked or for the behavior of the linker, scheduler, allocator or an
external provider.

## Tests

`api.program_validation` exercises both proof and refusal through MCP,
a partial inventory, conflicting options, a failed policy gate, a
budget-exhausted solver, incremental edits, cache-free reproduction,
and a checked program in the worker.
