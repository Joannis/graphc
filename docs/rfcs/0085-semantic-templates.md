# RFC 0085 — Checked semantic specialization

## Decision

Keep the [carrier theorem](0053-semantic-generics.md) for proof transfer.
A new `graphc.template/1` operation describes an ordinary function definition,
a positive version and 1–16 parameter declarations. Its instance is an
ordinary function and a `graphc.specialization/1` environment record.
Both records require specification access. Package members require semantics
18. Existing package identities and the canonical function ABI are unchanged.

Use `{"$param":"N"}` to substitute a complete value, never text or object
keys. A binding is concrete and is never recursively interpreted as syntax.
A definition contains exactly interface, effects and body. No implicit
host capability or lookup by name can enter a substitution. Provide all
bindings, use every parameter, and call exactly the set of bound functions.
Substitutions have a cumulative 1 MiB budget. After expansion the ordinary
checker still enforces shape, slot, effect, ownership and borrow constraints.

| Kind | Constraint |
| --- | --- |
| type | Concrete type with optional literal or parameterized ownership |
| ownership | `one_of` drawn from copy, owner, view, mut |
| dimension | Inclusive `min` and `max` between zero and the iteration limit |
| precision | `one_of` drawn from f32 and f64, preserving distinct precision |
| effects | Sorted subset of `allow`, applied to the instantiated signatures |
| function | Exact interface, effects and list of required laws |

The constructor `{"$qualify":"O","type":"bytes"}` applies ownership
parameter O to an owned storage type. A copy qualification requires an
inline value. The generic algorithm's required operations must type check
for each instantiated mode. A binding can further restrict a concrete
type's ownership. No implicit copy or conversion between precisions occurs.

## Evidence and invalidation

`graph.instantiate` checks a disposable overlay. Its changes install the
entry and manifest atomically via the normal review path. The identity
includes template UUID, semantic revision and canonical bindings. The
manifest refers to that template, the entry and each function argument.
The `specialization` query (revision 1) rederives the exact canonical body
and manifest, checks every callback and demands evidence for every law.
Module projection preserves these records. Verification, compilation and
execution check reachable manifests. The result `checked` concerns these
specific obligations. An algorithm's postconditions need their own proofs.

[Revision 2](0107-compound-laws.md) extends the following initial
scope to compound values and closed helper graphs.

`algebraic_law` (revision 1) uses the existing symbolic evaluator, solver
budgets and counterexample selection on closed, pure binary integer or
Boolean operations. Associativity checks both associations on arbitrary
triples, commutativity checks both orders on arbitrary pairs, and
idempotence checks equal operands. Any reached guard also violates the law.
Exhausting the solver budget leaves the requirement unresolved. No law is
inferred from a name, example or floating-point approximation. A change to
the typed callback reopens these checks. A dimension-only change can reuse
the proofs. The restricted copy-embedding family's all-zero example excludes
recursive encodings, whose subtree spans are nonzero. Concrete templates
can still instantiate those types.

See `api.specializations` for fresh and warm verification, counterexamples,
a stale draft, disallowed effects, changed revisions and unrelated builds.
