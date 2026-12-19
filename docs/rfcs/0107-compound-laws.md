# RFC 0107 — Algebraic laws over helper calls and compound values

## Decision

Keep [semantic template](0085-semantic-templates.md) syntax, bindings and
manifest identity. Extend the `algebraic_law` and `specialization` queries
to revision 2. A binary callback can take and return one discrete inline
type including records, fixed arrays and variants. Its implementation can
use a closed acyclic graph of pure helpers. No contract or example is
taken as an assumption about a helper.

Compare values at the same resolved type under their canonical input
constraints. A product includes all of its fields. A variant includes its
discriminant and the active payload. Canonical encoding forces unused lanes
to zero. Account for all reached guards on both sides of the comparison.
For associativity quantify over triples. For commutativity quantify over
pairs. For idempotence check the diagonal `f(x,x) = x`. That last check
alone leaves behavior on unequal operands unspecified.

Inspect the logical types to exclude even a deeply nested floating carrier.
Integer and floating ABI words can have the same physical layout. Use the
ordinary symbolic rules for the operations in helper bodies. Reject cycles,
host effects, dynamic storage and task groups. A solver timeout is
inconclusive. No unsuccessful law supplies changes for publication.

## Evidence

A law result includes the callback revision and a `closure` digest over the
transitive typed implementation. Read each body through the existing
`type_check` query, then expand the actual calls with the symbolic evaluator
and its ordinary formula limits. A callee edit can change the evidence even
if the callback itself remains byte-identical. An edit preserving the laws
requires no new template binding. A different array length can reuse all
established laws on the same operation.

The [reduction test](../../tests/Integration/compound_laws.py) merges records
with an eight-bit flag set and a completion variant. Replacing just the
innermost helper with left projection breaks commutativity. The test replays
the two argument orders in a worker, rejects compilation and publication of
the affected instance, then compares law-preserving changes with a clean
proof.
