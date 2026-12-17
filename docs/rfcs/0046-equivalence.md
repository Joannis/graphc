# RFC 0046 — Function equivalence and composition of proved guarantees

A passing test checks an example. A contract may leave parts of a function's
behavior unspecified. A rewrite can pass both and still change what a caller
observes. GraphC now accepts a separate request to prove two functions
equivalent. A [refactoring](0045-structural-refactoring.md) can require that
proof before review or staging.

## Claim and trust boundary

Compare two functions with equal resolved parameter and return types, effects
and capabilities. For every canonical argument tuple and every permitted
immutable input byte sequence, start each function with an empty output
buffer and the normal execution depth budget. Require one of two outcomes.

- Both succeed with the same typed return and, for writers, the same length
  and byte at every emitted position.
- Both fail with the same first runtime guard reason. The diagnostic UUID,
  source site and stack can change. A failure publishes neither a result
  nor partial output.

This is equivalence of entry-point behavior. It permits matching failures.
Use a contract to require safe evaluation. Time, memory, object bytes,
metadata, the stability of diagnostic locations and effects outside this
model are outside the claim. Functions requiring external capabilities are
unsupported, including when a replay or live grant is available.

The verifier uses the type-checked graph, the existing symbolic expression
semantics and the configured Z3 solver. It assumes correct type checking,
lowering, guard ordering, worker semantics, local store integrity and the
existing trust policy for imported query results. It starts no worker and
calls no host provider. Only the execution worker may replay a witness as
native code. A comparison cannot replace an obligation, authorize a change,
override a pin or discharge publication policy.

## Selecting a comparison

`graph.equivalence` takes `id` on the left and a view selected by `tx`,
`snapshot` or `branch` on the right. The default view is the head of
`main`. Choose the left view and the right function as follows.

| Additional fields | Left | Right |
| --- | --- | --- |
| `target` | `id` in the selected view | `target` in that view |
| `from` | `id` at that local commit | `id` in the selected view |
| `from` and `target` | `id` at that commit | `target` in the selected view |
| `tx` without `from` or `target` | `id` at the transaction base | `id` in the draft |

The optional `requires` field uses the contract precondition grammar. It
defaults to true. A restricted claim first requires proof that the predicate
is defined on every valid input and a satisfiable domain. A partial
predicate can return `details.invalid_input`. An empty or undefined domain
is unsupported. No proof word, result, call, constant, assertion or write
is available to the predicate.

Supply `left_contracts` or `right_contracts` to use established summaries.
Each is a nonempty array of at most 256 distinct contract UUIDs. Check every
contract in its own view. At the root or a reachable callee with listed
contracts, stop expanding that function and use its guarantees. Reject a
contract hidden behind another such boundary or unrelated to the selected
root. An unestablished contract blocks comparison, including when another
listed guarantee would suffice. A contract's own premises still require
verification.

The public C++ entry point is [EquivalenceChecker](../../include/graphc/Verification/Equivalence.h).
Construct it for a pair of immutable snapshots and options, then call
`compare` for each pair of roots. `statistics` covers both views since
construction. CLI and MCP share the same operation and `graph.describe`
topic. A session may select `graph.equivalence` on its own.

## Solving the comparison

Both translations share a single canonical frame and input array. Each has
its own local bindings, path guards, abstract call results and output cursor.
Arguments evaluate once in source order. Exact calls expand the checked
callee body with those argument terms. All writes consume the caller's
remaining capacity. Each failure condition excludes earlier failures.

Let `D` be the admitted inputs and `A` the conjunction of guarded,
established call guarantees. Search for a model of `D and A` with any of
the following properties.

1. An active abstract call has no applicable guarantee.
2. Only one side returns, or the guard reasons differ.
3. Both return and the return frames or output lengths differ.
4. Both return and a free word selects an in-range byte where they differ.

The word in the last case is arbitrary. Proving the absence of such a word
checks every output position. The byte comparison is independent of the
diagnostic limit on how many bytes to materialize.

A second proof rule applies to the same UUID across views with unrestricted
inputs and no explicit summaries. Identical checked closures give reflexivity.
Otherwise walk identical typed implementations, including resolved constants
and callee signatures, to the first changed implementation on every path.
Deduplicate these functions and require a universal equivalence proof for
each. This establishes equivalence by congruence, including under an
unchanged fold. Check both complete static depths first. Visit at most 32
changed boundaries with this rule. Each child has a changed implementation
so this rule never needs to recursively split that child.

The rule excludes changed writers. A writer may fail after different amounts
of discarded output. When an earlier write leaves little capacity, one
implementation could hit `output_limit` before its original failure. A
non-writing callee has no dependence on that prefix. An unchanged writing
context can safely use proofs for its non-writing subcomputations. If the
structural rule is inapplicable or a child comparison fails, try the whole
comparison. A caller may never supply the failing arguments or may ignore a
changed result.

Conversely, a changed caller can contain the same large computation on
both sides. If expansion reaches a limit and no contracts were supplied,
retry with at most 64 common non-writing functions. Require a matching
UUID and checked closure digest reachable from both roots. Walk the right
call graph in depth-first UUID order and stop descending at each match.
Account for each function once. Exclude all other comparisons previously
made by the same checker.

Represent each match with two shared uninterpreted functions of the
evaluated arguments. One gives a guard code, with zero denoting success.
The other gives a typed return, constrained to be canonical on success.
The immutable input bytes are identical within the pair. Every successful
or failing behavior of the real helper is therefore included, even when
its input depends on earlier calls. Enforce each guard at its actual
position on its path. This permits reasoning about rewrites around an
unchanged loop while retaining argument evaluation and the first failure.
An unsatisfiable mismatch proves equivalence. A satisfiable model allows
behaviors the implementation may never exhibit, so return `unknown`
without a concrete witness.

## Contract composition

This extends [RFC 0006](0006-contracts.md). The existing, sorted
`contract.assumptions` list may name several distinct contracts on the same
direct callee. Every direct callee still needs at least one established
contract. Reject duplicate UUIDs, unrelated subjects, proof cycles and
depth violations. Check every premise and propagate the maximum depth.
The formulation also applies to explicit summaries in comparisons.

For each active application with actual arguments `a` and established
cases `(Pᵢ, Qᵢ)`, check that the union of `Pᵢ(a)` covers the call. Use a
single canonical result and fresh output slice for the invocation. For each
applicable case constrain that same result and slice to satisfy a defined
and true `Qᵢ`. An inactive case's postcondition may be partial outside its
domain. Its guards must have no effect there. Prove space for the slice
after every preceding write.

Repeated calls of the same callee with identical symbolic operands reuse
the return and slice within one translation. A bounded set of pairwise
implications also equates results and slices when both calls are reached
and their arguments are equal on that path. The byte input is immutable.
The graph cannot inspect previously emitted bytes during execution. When
two successful slices are equal, their unread array tails can be chosen
equal too. Each application still checks its own preconditions and appends
its own bytes.

A proved [indexed postcondition](0033-proof-index.md) holds at every word.
First use it at the caller's arbitrary word. Additionally instantiate it at
indices used to read a direct abstract result and at positions relative
to the start of an abstract output slice. Substitute only the private index
of the callee formula, including its definedness. Keep the caller's path,
case selection, induction checkpoint and proof word fixed. An out-of-range
index is valid as a proof word because a proved guarantee must be defined
for all words. Executable bounds checks remain in force.

These rules also generate the caller's portable `graph.smt` formula.
Rendering a script still requires independent checks of all premises before
it can establish a conclusion. The paired comparison itself uses the
built-in verifier and produces no portable certificate.

## Results and limits

The reply identifies `id`, `target`, the semantic digests `before` and
`snapshot`, any requested domain or contract boundaries, `status`,
`reusable` and `stats`. When a comparison query ran, `key` identifies it.
The details can include both static depths and a `mode` of `identity`,
`congruence`, `exact`, `shared_calls` or `contracts`. Congruence lists the
UUIDs of its premises. Shared calls list the common `callees`.
Solver-backed checks report their solver outcome.

| Status | Meaning |
| --- | --- |
| `proven` | A structural derivation succeeded or the mismatch formula was unsatisfiable. |
| `disproven` | An exact model supplies an input with different observations. |
| `unknown` | Solver uncertainty or a model relying on abstract values, including uncovered calls. |
| `timeout` | The solver timed out. |
| `unsupported` | The selected comparison lies outside the fragment, lacks an established premise, exceeds an expansion limit or has incompatible signatures. |

Only `proven` sets `ok: true`. Malformed requests and type errors use normal
diagnostics. `details.counterexample` gives arguments, input if applicable,
a reason and the two observations. A successful side has `result` and the
writer's `output`. A guard has its reason and, where available, UUID and
site. Resolve `location`, `expression_id` and `revision` from the respective
view after cache lookup. Reassigning an expression identity cannot leave
a stale edit target in a cached witness. An output-byte mismatch also
gives `offset` and both byte values.

A concrete refutation uses the existing unsigned lexicographic witness
order, with the distinguishing output offset last. Canonicalization stops
for input buffers over 256 bytes or exhausted selection budgets. The exact
model still refutes the claim. Materialize at most 4,096 bytes per buffer
and 1,024 segments per output, indicating omissions. A model marked
`abstract: true` may be unreachable and cannot refute a claim.

The checker retains at most 4,096 functions and 64 MiB of serialized typed
functions per view. Acyclic static depth must fit 256 frames in both views.
Symbolic expansion permits 128 nested evaluation levels, 64 unrolled
iterations per fold, 65,536 charged slots per translation and 4,096 output
segments. A separately proved inductive contract can summarize a larger
fold. Each contract can name up to 4,096 premises. Limit the retained
preconditions and postconditions together to 65,536 expression slots per
set of summaries. Generate at most 64 extra congruence implications and 64
additional index instances with an additional 4,096-slot budget per
translation. Omitting extra instances weakens the available facts. Only a
proof from the remaining facts can succeed.

## Transactional gate

`graph.refactor` accepts an optional `equivalence` field, default false.
The gate compares the original view with the final private fork across
the entire canonical domain. It runs after ordinary authorization and
staging checks and before policy verification. Neither `verify: false` nor
`summary_only: true` disables a requested proof.

- `true` checks each touched pre-existing function and all of its transitive
  callers in either view. New helpers participate through their callers.
  A removed function, incompatible interface or empty scope blocks the gate.
- An object with a nonempty `roots` array checks only those distinct,
  affected pre-existing functions. This lets a client preserve an entry
  while deliberately changing a helper's signature. Optional `left_contracts`
  and `right_contracts` must be usable from every selected root on that side.
  This result makes no claim about omitted entry points.

Check at most 256 roots, in UUID order. The `equivalence` report includes
`scope`, `affected`, `requested`, `checked`, `status` and phase-local `stats`.
The `items` page and `total` describe successful proofs. Stop at the first
unproved root and include its `failure` regardless of pagination. A failed
gate returns no review digest, leaves the original transaction intact and
preserves the previous successful review. A successful proof can still be
followed by a failed policy check.

Include `equivalence` exactly as supplied in the object hashed under
`refactor-plan` in [RFC 0045](0045-structural-refactoring.md). Requests
omitting the field retain the original digest recipe. Stage by handle or
with `if_review` only after rechecking the same plan under current launch
settings. A plan with a removed or changed gate has a different identity.
The review cannot grant specification access. A subsequent edit can change
the draft and requires its own comparison. Publication still checks the
launch policy and branch head.

## Reuse and compatibility

The new private `equivalence` query uses version 1 and the solver
environment, including Z3, solver limits, canonicalization, composition
and semantic versions, `max_subproofs`, `max_shared_calls` and the
shared-call logic `ALL`. Its subject is the right UUID. Parameters are
`left`, `left_closure`, `right_closure` and `requires`. The checker constructs
these parameters after resolving both immutable views. A remote request
cannot supply a closure digest or verdict.

Hash the following canonical arrays under `equivalence-closure`.
UUIDs and digests use their canonical strings.

- An expanded node uses `[1, id, "body", type_check_output, ...children]`,
  with `[callee, child_digest]` pairs sorted by callee. Typed output includes
  resolved types, constants, call interfaces and effects.
- A summarized node uses `[1, id, "guarantees", resolved_signature, ...claims]`,
  with `[contract, verify_contract_output]` pairs sorted by contract. Recheck
  the theorem, subject, statement digest and depth before reuse. An
  implementation change that preserves the established theorem and depth
  can preserve the caller's proof.

Structural premise queries use ordinary tracked child reads. A cache hit
never counts as a solver invocation. Verbose comparisons separate left
and right query statistics under `left_queries` and `queries`. Top-level
counters cover both. Store only proven and canonical concrete results.
Paired comparisons are local and excluded from signed cache exchange.
Contract and proof queries move to version 7 and SMT rendering to version
6, each with a new source stamp and composition limits in the environment.

These operations extend wire version 2. Existing graph payloads, statement
digests, executable semantics, object ABI, worker protocol, portable SMT
manifest and SQLite schema remain compatible.
