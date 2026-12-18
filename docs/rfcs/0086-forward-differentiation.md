# RFC 0086 — Forward-mode automatic differentiation

## Decision

`graph.differentiate` reads a typed, pure, acyclic call graph and produces
a transaction proposal containing ordinary executable functions. Its
`forward_ad` query (revision 1) computes one dual function per distinct
source function. The `check_derivative` query (revision 1) rederives the
artifact and compares each generated revision and type checks the bodies.
The protected `graphc.derivative/1` environment record pins the source,
entry, normalized parameters and derivation artifact. Include the source
and provenance when projecting a component. Package members require
semantics 18. Check the source's resolutions when selecting a derivative,
even though a transformed call points at a different callee.

A source change requires explicit regeneration and replacement of stale
provenance. Editing a generated body invalidates the association. Ordinary
contracts, tests and build policies apply independently. Rederivation
establishes correspondence to this transform. It does not prove calculus
rules, continuity, numerical stability or the absence of rounding error.

## Transformation

Dualize each floating leaf to `{primal, tangent}` at its original precision.
Integers and Booleans are passive. Traverse fixed arrays and inline
records structurally. Constants receive zero tangents. Use explicit lets
to evaluate left and right once, then the primal before its tangent.
Remap de Bruijn indices through those lets, including both loop bindings.
Propagate tangents through arrays, records, direct calls, bounded folds,
arithmetic and floating casts. For inputs x, y and perturbations dx, dy,
multiplication gives dx*y + x*dy. Division computes p=x/y then
(dx-p*dy)/y. Use the same guards and precision as ordinary arithmetic.

The interpretation differentiates ideal arithmetic along the selected
execution path with each operation rounded to GraphC precision. Floating
casts round the incoming tangent at the target precision. Comparisons use
primal values, control and assertions follow the primal path, and the
derivative at a branch boundary is the selected branch's derivative.
A tangent can overflow even when the primal returns. Floating-to-integer
conversion, comparison of active aggregates, effects, recursion, task
groups and unsupported operations fail closed.

## Requests

* `{"mode":"jvp"}` exposes the dual interface for an arbitrary tangent
  direction and a possibly aggregate result.
* `{"mode":"partial","coordinate":1}` returns one scalar derivative.
  Count floating input leaves from zero in argument order, array order
  and lexicographic field order, skipping passive leaves.
* `{"mode":"gradient"}` is the default. For a scalar floating result,
  return the primal value and derivatives grouped by argument index.
  The result fields `d0`, `d1` etc. have the input shape with passive
  leaves removed and scalar derivatives at the result precision.

The gradient performs a forward sweep per coordinate, up to 32. The
transform admits at most 64 functions and 512 KiB of generated payloads.
All normal type, frame, nesting and execution limits remain in force.
`api.differentiation` exercises analytic derivatives, finite differences,
provenance checks, guards, vector products and a standalone executable.
