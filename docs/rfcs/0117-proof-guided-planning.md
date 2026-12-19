# RFC 0117 — Proof-guided implementation planning

## Decision

`stdlib.plan` accepts a composition request plus optional `construction`
budgets. The proposal is read only. The `graphc.plan/1` report records
selection rounds, failed edges, remaining search budgets, the hypotheses
actually generated, concrete refutations and verification keys. It has no
authority on replay. Existing resolution manifests and policy checks are
the only selection pins. No change to their formats or query keys.

1. Run the existing standard library resolver on a detached graph. It can
   select an implementation, instantiate generics, schedule calls, solve a
   hierarchy or replay a pinned plan. Explicit identities, schedules,
   external boundaries, waypoints, foreign targets and pinned requests are
   never replaced by synthesis.
2. On an eligible gap, read a typed root relation and an example within its
   domain. Reject a contradictory example. Use the planner's actual failed
   step to derive a missing primitive's local signature, relation and
   example. Calculate intermediate sample values through the existing
   ground evaluator. For signed division and remainder, declare both
   denominator and overflow exclusions. The outer proof must establish
   these exclusions. Never add them to the caller's preconditions.
3. For an unavailable direct scalar result, try the bounded scalar grammar
   from RFC 0116. Require the candidate relation to be determinate before
   synthesizing. Validate every generated body with the ordinary verifier,
   refining search from concrete disproofs as in RFC 0115. A test cannot
   authorize an implementation. No solver timeout or inconclusive result
   counts as a proof.
4. Ask the existing `stdlib.propose` gate to derive local semantic records
   for a verified body. Retry the original request unchanged. The strategy
   must satisfy the same hard constraints and the wrapper must have a
   checked end-to-end contract with no outstanding obligations. Verify the
   aggregate view against launch policy, including independent tests of
   sources and generated calls. New selections require specification
   review. Return one batch or no changes. Normal preview and commit still
   enforce authority and concurrency checks.

## Scope and bounds

At most three generated bodies by default (zero for reuse only, six
maximum), 96 inspected candidates (512 maximum) and 12 implementation
verification attempts (64 maximum) across the entire request. Each round
retains ordinary composition and solver bounds. At most 256 changes.
Stop on a repeated ineligible goal. Attempted records for a rejected plan
are diagnostics on disposable views, never registered components.

The first synthesis grammar supports pure, concrete Boolean and i64
functions of up to eight arguments. Automatic step synthesis follows the
existing binary equality scheduler. An unsupported request can still be
satisfied by existing implementations. An ambiguity or search failure
may require a better specification or more library coverage.

[Acceptance cases](../../tests/Integration/planning.py) cover complete
reuse, partial reuse, multiple missing steps, counterexample refinement,
guarded division, an ambiguous relation, mandatory resource and effect
constraints, policy and budget rejection, warm and fresh results,
execution, replay and stale evidence.
