# RFC 0053 — Semantic generics and proof transfer

## Decision

Extend [semantic discovery](0051-semantic-library.md) with checked families
of ordinary graph functions. Keep the existing type system, verifier, test
worker, compiler and evidence store. A type pattern in a search can still
match existing functions. A family additionally supplies the implementation
and proof needed to construct a previously absent instance.

An operation node with format `graphc.generic/1` links to an implementation,
its subject and an ordinary contract. It specifies a positive version, an
interface, parameters and a portable example. The representative must be
closed and have the carrier signature. Each selectable package family belongs
to the same direct dependency as its public representative and uses one of
that export's pinned contracts. Packages containing declarations use
`graphc.bundle/3`. Readers also accept the two previous formats with their
original contents. Components include the representative and its obligations.

The family UUID derives from the implementation and pattern. An instance
subject UUID derives from the family UUID and canonical bindings. Different
types, sizes or strategies cannot overwrite one another. Each instance has
its own specification, applicability, implementation, unit test and evidence
references, sharing the underlying capability. A `graphc.instance/1` field on
the instance's ordinary contract pins the declaration UUID, revision and
bindings. Its environment edge is validated like the other contract edges.
Conflicting revisions require an explicit update.

## Proof rule

The `generic_theorem` query (revision 1) checks a proof on a representative
with `i64` elements. It also checks that the program, precondition,
postcondition and optional loop invariant commute with renaming elements.
The trusted rule is restricted to the following interpretations.

* `total_order` permits integer types through 64 bits. Every supported order
  embeds monotonically and injectively in the order of `i64`. For `u64` the
  mathematical embedding subtracts 2^63 from the unsigned rank. No runtime
  cast or arithmetic implements this correspondence.
* `copy` permits canonical inline values with no floating-point lanes. A
  particular invocation contains finitely many distinct elements. The slot
  limit bounds their number well below 2^64. Assign a different carrier word
  to each distinct value. The checked operations cannot invent another
  element, inspect a field of an element or compare their order.
* The optional `N` ranges over a declared inclusive interval within 1–63,
  subject to the concrete signature's slot limits. An inline vector with
  capacity equal to the upper endpoint represents every shorter sequence.
  A fixed array of length `N` maps to a vector with exactly that length.
  A bounded vector maps to one with the same live length. The rule permits
  length and indexed access and forbids observing capacity. Runtime vector
  views are restricted to ordered one-word elements.

Check symbolic roles separately from concrete types. An ordinary index,
literal or accumulator of type `i64` cannot be used as an element `T`.
Conditionals must agree in both branches. Array construction, access,
replacement and equality preserve roles. Loop locals have distinct index,
element and accumulator roles. This yields the same control decisions,
indices and guards under the embedding. Transfer the resulting universal
statement to a concrete domain by restriction. The checker rejects unsupported
operations including casts on elements, mutation, external calls, recursion
and arbitrary callees. It never uses an implementation name as a proof rule.

`verify_contract` revision 10 rechecks the resolved signature, instance UUID,
declaration revision, concrete types and exact body, formula and invariant.
It queries the theorem through the ordinary incremental engine. For a
nontrivial precondition the verifier must also establish that the specialized
domain has a witness. For example, a representative requiring at least
three elements may have a valid proof but cannot supply a one-element
instance. Resource exhaustion or an unsupported obligation leaves transfer
unestablished. `smt` revision 9 exports the concrete obligation independently.

When a representative fails verification, the `unsupported` diagnostic
identifies its contract and reports the verifier status and available
reason. A proof scoped to a fresh arena also blocks transfer. The
diagnostic distinguishes these cases during package review, even when the
failure precedes the ordinary list of obligations. The theorem and
contract query fingerprints include the [proof rule](../../lib/Verification/Parametric.cpp).

The evidence records the family theorem's artifact and derivation, the
representative body and claim revisions, and the original proof artifact.
The instance contract remains independently addressable. New bindings can
reuse the carrier theorem while still requiring new type checks, fixtures,
target objects, domain checks or consumer implications. Editing a test alone
cannot invalidate the mathematical proof. Selecting a derived function
always checks and pins its contract, even for a structural request. Replay
never repeats discovery.

## Planning and authorization

`stdlib.get_generics` pages declarations and proof references.
`stdlib.generalize` checks a local representative and proposes a declaration
and example test under the normal publication policy. Both the declaration
and instance records require specification authority to stage. The proposal
does not grant authority. The ordinary worker checks the example separately.

Concrete inputs can infer bindings. An explicit `generic` UUID and `bindings`
can also constrain discovery or an individual dataflow step. Bound expansion
to 16 new instances and 32 possible type sequences per step. Report
truncation. Shape inference produces candidates only. Run ordinary contract,
effect, target and evidence checks on a disposable overlay and recheck all
selected calls in the wrapper. A snapshot overlay cannot be committed.
Return changes only for the chosen instances, once per subject, followed
by the normal wrapper and resolution. A new cross-target fixture requires
target execution before it can count as empirical evidence.

## Validation

[MCP tests](../../tests/Integration/semantic_generics.py) exercise proof
reuse across widths and sizes, unsigned extrema, records, repeated borrowing,
type-directed multi-input composition, worker execution and restart replay.
[Invalidation tests](../../tests/Invalidation/SemanticLibrary.cpp) check
authority, detached snapshots, portable component closure, empty domains,
forged bodies and pins, and arithmetic that is valid only on the carrier.
