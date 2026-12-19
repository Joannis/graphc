# RFC 0115 — Counterexample-guided implementation repair

## Decision

`graph.repair` takes the UUID of a local function and an optional request.
It reads the selected immutable view, including drafts. There is no write to the
branch, transaction, declarations or evidence policy. The operation returns a
proposal for a normal `graph.batch` and the digest of the candidate it checked.
Review and commit still use the existing optimistic concurrency and authority
checks. There is no new query format, proof rule or mutable repair cache.

## Search and evidence

1. Ask the ordinary obligation queries about the subject's contracts. Require
   at least one concrete disproof. Preserve the contract revision, evidence
   keys, canonicality and actual arguments. Ignore abstract checkpoints and
   indexed witnesses. Do not assign an expected result from a failed run.
2. Enumerate typed sites of a pure, call-free inline function in source order.
   Search comparison and arithmetic substitutions, Boolean alternatives,
   branch reversal, same-typed arguments and integer literals, including
   neighboring values and constants from the postcondition. Restrict the
   search to an optional expression UUID or path. Optionally pair disjoint
   edits. Attribute slots such as loop ceilings stay fixed.
3. Stage each prospective mutation on a detached fork using the normal revision
   guard and expression tracking. Enforce implementation access even for a
   specification author. Type check and try the existing ground evaluator on
   previously refuted inputs. Reject a false postcondition. If evaluation is
   unsupported or fails, defer to the verifier.
4. Check every subject contract again on the trial. A new concrete disproof
   joins the filter. Only a proven trial can reach full graph verification
   under the launcher policy, including tests and caller obligations. Return
   a single proposal if everything passes. Record a policy rejection separately
   so a later wrong guess cannot hide it. Unresolved returns no changes.

## Limits

Default 96 candidates and 12 verifier attempts, at most 512 and 64 respectively.
One edit by default, two by request. At most 32 contracts, 32 KiB of body, 64
witnesses with arguments up to 4 KiB each. Limits bound search, including work
on a warm run. The ordinary solver and worker limits apply per obligation.
The initial grammar is incomplete. An exhaustive search within this grammar
can still miss a valid implementation. A passing contract may underspecify
intent. Use adequacy checks and review the diff before adoption.

[Integration cases](../../tests/Integration/repair.py) cover iterative
refinement, bounded failure, interacting edits, protected assertions, caller
and test regressions, stale application, implementation-only authority and
warm versus fresh execution.
