# RFC 0099 — Reverse-mode differentiation and vector–Jacobian products

## Interface and trust

Extend [RFC 0086](0086-forward-differentiation.md) with two requests.
For `{"mode":"reverse"}` the source returns a floating scalar and the
implicit seed is one. For `{"mode":"vjp"}` the generated function takes
an extra final argument matching the source result, which may be an
entirely floating product. Given a seed v and the source Jacobian J,
the generated result contains the original `value` and the input
components of Jᵀv grouped as `d0`, `d1` and so on. Omit passive
coordinates. Each returned derivative has its input precision.

Use the `reverse_ad` query, revision 1. Its derivation artifact includes
the transitive function revisions, generated body, primal and reverse slot
counts and number of let layers. The existing `graphc.derivative/1`
record and `check_derivative` rederivation cover both modes. Keep the
mathematical and rounding assumptions of RFC 0086. Order of accumulation
and precision may cause forward and reverse results to differ.

## Algorithm

Inline pure acyclic typed calls and resolve bindings to a compile-time
sequence of scalar steps. Preserve strict primal evaluation and the
guards on inactive branches. An array update computes its replacement
before checking bounds. A fold checks the count before evaluating its
initializer. Unroll the bounded iteration space with masks for dynamic
counts. Split products by their existing layout, using conditional
selection for data-dependent indexing.

Visit the primal steps once in reverse topological order. Accumulate all
contributions to a shared scalar before propagating its adjoint. For
p = x/y and adjoint g, propagate g/y to x and −(g/y)·p to y.
A branch directs the incoming adjoint along the selected path. Reverse
casts round at the source precision. Reassemble independent consecutive
operations into ordered record bindings, retaining even unused primal
checks. Emit one ordinary function without runtime tape allocation.

The source closure is limited to 64 functions. Limit reverse folds to
64 steps, inlining to depth 96 and 32,768 expression visits, and the tape
to 4,096 scalar entries. Ordinary expression, storage, signature and
generated payload limits also apply. No truncation or approximate
fallback is permitted.

`api.reverse_ad` compares gradients with forward sweeps and finite
differences, checks v·(Ju) = (Jᵀv)·u, exercises guarded control,
aggregate updates, mixed precision, stale provenance and cache bypass,
and runs a standalone optimized executable.
