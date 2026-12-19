# RFC 0114 — Hierarchical composition with checked subplan pins

## Decision

`stdlib.compose` can accept a map of `goals` and a schedule that names
them through `step.goal`. A name has request-local scope. A goal can be
a semantic search request or another schedule. Check for cycles, unused
declarations, missing goals and excessive depth first. Solve each named
goal once in dependency order. A reference at a later step uses the same
verified definition. Distinct calls can pass different arguments.

Use a detached graph, the current catalog and normal planner for every
subproblem. Require a result law and an example for each subgoal. Check
its generated wrapper theorem and test and use the normal proposal gate
for its derived local binding. Inherit hard environment and evidence
requirements. The root must prove its claim and pass the launch policy
including any additional required examples. A failure at any point
returns no changes. On success the result is one proposal for
`graph.batch`. The user must have specification authority to publish
the new claims. Planning cannot promote code automatically.

## Automatic decomposition

`partition:1` or `partition:2` accepts a typed equality of the result to
a pure binary term over i64 and Boolean arguments and literals. Require
a concrete root example in the admitted domain. Partition the typed
predicate into one or two levels of operators per goal. Reuse shared
subterms in a schedule and identical subgoals across schedules. Use the
ground predicate evaluator to derive intermediate expected values for
that example. Independently test the final caller-supplied result.
Translate each operator into a local proof requirement over its formal
arguments. The resulting program contains calls to selected functions
and wrappers. Never insert an arithmetic implementation from the law.
An unsupported expression, absence of a callee, unmet precondition or
unproven wrapper remains an obligation.

## Identity, bounds and trust

`graphc.resolution/6` is a dataflow resolution whose request includes
one or more `subplan` pins on steps with fixed implementation identities.
An environment edge pins each child resolution. Require the exact
revision, entry, target, policy, evidence and wrapper theorem. The
`library_resolution` query advances to 6 and reads child identities.
Build and replay recheck the selected closure, including all reachable
child manifests. Effects and aggregate resources still use the ordinary
graph checker. A changed leaf invalidates its selection even if its
wrapper retained the same expression. Earlier formats and pure flat
plans retain their original encoding.

This first hierarchy requires pure native-target calls. It does not
delegate external trust, recovery, resource ownership or test authority
to a child. Limit requests to 256 KiB, 12 named goals, eight levels of
nesting, eight steps per goal, 64 scheduled calls and 256 proposed
changes. Automatic partition bounds operator applications to 32. The
schedule count measures definitions and call sites. It is not a bound
on dynamic work. Use the aggregated resource checker for invocation
bounds.

## Validation

`api.hierarchy` checks automatic decomposition, child reuse, cycles,
failing examples and parent postconditions, protected revisions and
stale leaf code. Compare the selected graph, evidence and compiled
objects across warm and uncached sessions. The executable runs in the
worker.
