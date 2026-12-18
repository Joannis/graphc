# RFC 0079 — Consumer proofs over selected guarantees

## Decision

A consumer can publish the exact property it uses as a contract on the
original function. A `projection` field selects an implication proof from
one to sixteen other contracts on **that same function**. For example, an
identity theorem can establish nonnegativity on the nonnegative domain.

```json
{
  "subject":"$identity",
  "projection":"graphc.guarantee/1",
  "contract":{
    "requires":["ge",["arg",0],0],
    "ensures":["ge",["result"],0],
    "assumptions":["$identity_law"]
  }
}
```

Name this contract in the calling function's assumptions. Its subject is
still the actual callee. There is no executable wrapper or new call frame.
A semantic package can carry this local claim over a public direct
dependency. The subject and the premise must both be published. Pin both
imports using the existing package descriptor rules. Private or transitive
claims never acquire visibility through the projection.

## Verification

Resolve the actual signature and require pure inline parameters and
results. Reject other proof annotations on the same contract. Check every
premise recursively, then use the verifier's ordinary symbolic call with
fresh arguments. Require a nonempty safe domain, coverage by the union of
the source domains and the requested property for every return satisfying
all applicable guarantees. Preserve the existing proof-index rules.
Unproved premises block verification. An abstract countermodel shows an
insufficient summary and cannot establish a concrete failure.

Export the same conditional implication in the assumptions-first SMT
plan. Mark the projection in its summary. The execution depth is the
maximum depth of the source contracts, with a separate bound on the
proof traversal. Export alone supplies no evidence.

## Incremental behavior

The implication depends on the checked interface, each source statement
and each validated proof output. A caller depends on the projected
statement and its checked output, including execution depth. Changing a
source guarantee rechecks the implication. If its result and the selected
statement remain identical, a validated caller proof stays reusable.
Weaker coverage, an invalid implementation or a changed depth bound
cannot use the old result without validation. Code generation and
executable tests still depend on the actual implementation.

Use `verify_contract` and `verify_proof` version 14, `smt` version 12 and
the existing contract node, query cache and evidence exchange. The
optional annotation has its own version. No change to executable
semantics, lock format or signing authority is required.
