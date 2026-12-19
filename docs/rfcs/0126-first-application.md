# RFC 0126 — Check initial guard failures before nested algebraic laws

An associative law requires both totality and equality. A callback such
as integer division admits a short counterexample to totality. Submitting
both nested divisions and all guard checks in one initial query can exhaust
the default solver timeout even for that simple case.

`algebraic_law` revision 3 first applies the concrete callback to the
first two arbitrary arguments. For an associative or commutative law
with a potentially failing first application, try the validity constraints
and the failure of that application alone. A satisfiable witness disproves
the law, since this evaluation is required on its left side. Preserve the
ordinary canonical witness procedure. Report every actual solver call.

On any other outcome, including an inconclusive preliminary query, require
the original full law check with all guards. Idempotence keeps its single
diagonal application. No auxiliary check can establish a law. The
[regression](../../tests/Integration/specializations.py) replays the
concrete division failure, changes the enclosing reduction's dimension
and checks reuse. [Compound carriers](../../tests/Integration/compound_laws.py)
also exercise ordinary totality, transitive invalidation and fresh execution.
