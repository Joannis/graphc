# RFC 0102 — Publication policies for reviewed semantic analyses

## Decision

Allow an operator to require selected semantic analyses on the entire
snapshot. A locally successful model check can then prevent a regression
on a later commit, build or live update. The implementation uses the same
analysis queries as a direct request. There is no second proof store and
no policy file access from an agent request.

Use [the existing launcher](0027-evidence-policies.md) with
`--policy-file FILE`. Version 1 remains byte-for-byte compatible. Version 2
retains `require`, `subjects`, `pins` and `public_interface` and adds a
nonempty array of at most 32 distinct `analyses`, each at most 128 KiB in
canonical encoding. The 1 MiB file limit still applies.

```json
{
  "format": "graphc.policy/2",
  "require": [],
  "analyses": [
    {
      "op": "graph.verify_temporal",
      "id": "20000000-0000-4000-8000-000000000002",
      "request": {"initial": false, "eventually": ["arg", 0], "fair_events": [true]}
    }
  ]
}
```

The example requires eventual truth of a Boolean state under a fairness
assumption about the event `true`. Only the stated model is checked. The
operator reviews the subject, input domain, properties, budgets and
assumptions together. The checked scope never expands to unmodeled events,
real devices or external activity.

## Rules

| Operation | Subject | Rule |
| --- | --- | --- |
| [graph.adequacy](0091-adequacy.md) | Contract | Require `determinate`, optionally with `intent`. A determinate relation can still specify the wrong behavior. |
| [graph.certificate](0098-certificates.md) | Contract | Require a checked, proven certificate. No mode or client-supplied proof. |
| [graph.validate_translation](0093-translation.md) | Function | Check the selected CPU target's emitted LLVM IR, with optional `requires`. No replacement, triple override or claim about final machine code. |
| [graph.verify_temporal](0094-temporal.md) | Function | Check the explicit model or symbolic induction request. |
| [graph.verify_crash_consistency](0096-crash-consistency.md) | Function | Check the storage model and any recovery function. Require reviewed reference and observer digests. |
| [graph.verify_distributed](0097-distributed.md) | Function | Check the declared message schedule model. Require a reviewed reference digest and any observer digest. |

The last five rows require `proven`. Model requests include their initial
state and omit trace paging. For the last two rows, specify UUIDs in
`request.specification` and, where used, `request.observe`. Put the
corresponding closure digests from the reviewed direct report in the
rule's `references.specification` and `references.observe`. A change to a
helper used by a reference requires a new review even if the new
reference also passes. Candidate code and recovery can evolve under the
same rule. A contract UUID selects its current statement. Use `pins` to
protect a reviewed revision and `public_interface` to bind exported
signatures. Rule subjects, observers, references and recovery functions
remain roots for unused-code queries.

## Evidence and enforcement

Normalize empty requests to absence. Sort the rules by their complete
canonical encoding, then include that array in the policy identity.
The `analysis-rule/1` digest identifies one rule. It is separate from the
query key and evidence digest. A policy edit leaves unchanged raw analyses
eligible for normal incremental verification. A library resolution bound
to another launch policy still needs explicit re-resolution.

Whole-snapshot verification checks ordinary publication requirements first.
Each rule must then yield reusable evidence with the required status and
matching review pins. Missing subjects, incorrect kinds, changed references,
unsupported expressions, exhaustion and inconclusive results deny
publication. See `analysis_checks` for the successful count and the verbose
`results` entries of kind `analysis` for scope and evidence identity.
Inspect `diagnostics` for failed rules and call the corresponding tool
on the same view to retrieve a witness. Scoped verification by UUID
cannot authorize a commit.

The launch policy also governs checked application builds and live
activation. Live review includes the exact rule and evidence identities.
An unsuccessful update keeps the active generation and state. A CPU
translation rule cannot authorize WebAssembly publication. Direct
exploration of a draft is still possible. The operator must protect
the launch configuration and enforce the intended policy on every writer.

See [the completion tracker](../../examples/completion.py) for seven
rules on one program and [the integration tests](../../tests/Integration/analysis_policy.py)
for changed references, failed reloads, locked builds, unknown outcomes
and warm versus cache-disabled reports.
