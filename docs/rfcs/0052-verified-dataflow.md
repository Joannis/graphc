# RFC 0052 — Verified dataflow composition

## Decision

Add an ordered, acyclic call schedule to [semantic resolution](0051-semantic-library.md).
Preserve the ordinary function, type checker, call-summary verifier and execution
worker. A dataflow plan adds a single function containing calls, lexical
bindings, optional conditions, inline projections and ownership transfers.
A repeated operation is a new call site. A repeated reference is one value.
No operation name in a search request authorizes an implementation.

Use `graphc.resolution/2` for schedules. The existing `graphc.resolution/1`
format remains valid only for a pipeline. The environment record contains
the canonical requirements in `request.steps`, the chosen calls in `steps`
and a pin to the generated theorem when needed. The nth request corresponds
to the nth chosen call. The entry identity uses the `library/dataflow/1`
domain. Keep the existing per-entry manifest UUID. The `library_resolution`
query advances to revision 2 to include wiring in lowered unit provenance.
Both formats follow the same package visibility and component closure rules.

## Scope and evaluation

A request declares concrete input types, a result type pattern and one to
eight steps. The optional depth limit also bounds the call count. Each step
can specify its own selector, parameter and result patterns, formal laws,
required sites, constraints and evidence policy. Shared type variables have
one substitution across the schedule. A step cannot remove a caller's
effect, domain, target, resource or verification requirement.

References are zero-based. `["arg",i]` refers to an entry parameter.
`["step",i]` requires an earlier step. `["field",source,name]` projects
an inline record. `["literal",type,value]` is a validated inline constant.
A conditional step requires both `when` and `otherwise` sources. Only its
true arm evaluates the call. Its false arm supplies the indicated value.
The last step supplies the return value. An explicit schedule preserves the
order of every effect, even when a result has no later uses.

Compute lexical depths after checking references. Copy inline values, move
owners, borrow owners for views and keep the normal exclusive argument
rules. Check the entire emitted function on a private fork. In particular
a valid reference cannot justify reusing a moved value or retaining a loan
across a conflicting use. Branches must agree on which owners remain live.
No concurrent execution or implicit duplication of an owner is introduced.

## Planning and proof

After direct selection, an equality between the result and a supported
binary expression can guide composition. Visit subexpressions in postorder
and share identical subterms. For every operation, search for a callee whose
contract implies the local equation. Emit calls only. A matching pattern
is never proof. Other requests can specify the shape with typed steps, or
use the original bounded pipeline search. A schedule search considers at
most 512 expanded paths, 8192 candidate connections and 16 full checks.
Exhaustion is an unresolved obligation.

The stage match uses the callee's declared domain provisionally. A global
formula, an explicit entry domain or any nontrivial callee domain requires
a wrapper theorem. Prove that the requested domain is inhabited and that
all reachable call sites satisfy the callee requirements, including under
branch conditions. Use one premise per distinct contract and apply it at
every call. A theorem about safety alone leaves a behavior obligation if
the caller supplied no functional law. A structural program with no requested
law and unconditional stages can still carry outstanding obligations.
An abstract countermodel cannot be reported as a concrete failure.

Both proposed plans and pinned replays expose `compatibility_scope` for
the whole program. `structural` means there is no wrapper theorem.
`safety` means that the requested postcondition translates to `true`.
For example, `formal_proof` alone requires the verifier to establish
guard safety, including every reached call's domain. It supplies no rule
for what the program must return. In both cases the proposal retains
`end_to_end_behavior_unproved`. `checked_contract` refers to a proved
wrapper postcondition supplied by the request. The scope describes the
requested formula, without judging whether it completely characterizes
the result. This field is derived from the validated selection. No new
pin, proof or change of manifest identity is needed.

Replay reconstructs the schedule, wrapper, per-site requirements, selected
evidence and theorem and compares their pins. It performs no inventory
search. Adding an unrelated candidate cannot change a pinned decision.
Untrusted imports cannot attach a schedule to an old-format manifest.

Plans and replays report `domain` when the effective request restricts
`requires`, `sizes` or `memory_bytes`. An additional precondition
accepted in a conditional plan becomes part of that pinned domain.
Supplying only the manifest UUID and revision must still expose the domain
and outstanding `obligations`. Reconstruct them from the checked selection,
its [resource evidence](0055-composable-bounds.md), target and policy.
Keep provider assumptions, missing end-to-end properties, insufficient
capacity and unverified foreign fixtures visible.

`wrapper_test_required` indicates the absence of a unit fixture when
policy requires one. An integration fixture cannot fill that role.
Adding a unit fixture changes this diagnostic without changing the pin.
Actual test results are separate evidence. Publication still checks the
applicable policy and every attached test. These response fields leave
manifest and query identities unchanged.

## Validation

[The worker demonstration](../../tests/Integration/verified_composition.py)
proves a file-to-record law over the immutable input snapshot. The application
specifies decimal place values and all three admissible widths independently
of the parser's accumulator. It distinguishes syntax error, range error and
success. This covers the closed schema in the example, including rejection
of non-ASCII, excess bytes and leading zeroes. It assumes the caller supplies
the file contents. It does not certify a filesystem provider or general JSON.

The same suite exercises two inductive contracts for runtime vector and
string scans. The arbitrary proof index ranges over the entire prefix and
each individual predicate tests its index before accessing storage.
[Invalidation tests](../../tests/Invalidation/SemanticLibrary.cpp) change
wiring, conditions, local requirements and one selected test, comparing
persistent and cache-disabled validation.
