# RFC 0084 — Higher-order functions with finite environments

## Decision

Use closure conversion during structured authoring. A dynamic function value
is a [variant](0082-variants.md) with one tag per alternative and named
capture fields. It can cross call and worker boundaries, be constructed by a
factory, stored as ordinary data or returned by a function. Its elimination
site supplies a closed dispatch table. The same representation can support
different operations, just as a record can be consumed by different functions.

A callable in any of the forms below is one of

* a function UUID (including a batch reference)
* `["partial", uuid, ...expressions]` for leading arguments
* `["lambda", ["parameter", ...], expression]` for a lexical function
* `["callback", value, {"tag":[uuid, "field", ...], ...}]` for runtime dispatch.

Use `ref` to access lambda parameters and outer named bindings. The enclosing
function's arguments remain available via `arg`. Raw locals keep their source
indices. Duplicate active names and missing references are errors. A callback
projects the listed fields of its selected tag, in the order listed, before
the actual arguments. The ordinary call checker enforces each resulting
signature. All branches must agree on their result and satisfy the caller's
effect and capability declarations. A `case_index` witness checks coverage
even for a single arm and after edits to shared types.

## Evaluation

These expressions start a structured body or appear inside structured code.

| Form | Meaning |
| --- | --- |
| `[apply, fn, ...args]` | Evaluate arguments once and call, even if a parameter is unused. |
| `[map, fn, sequence]` | Replace each array, inline vector or string element with its image. |
| `[filter, fn, vectorOrString]` | Retain elements whose predicate returns true, preserving order. |
| `[map_into, fn, sequence, initial]` | Append images to an inline vector or string, permitting a different element type. |
| `[reduce, fn, sequence, initial]` | Left fold with arguments accumulator and element. |
| `[reduce_each, fn, collection, initial]` | Use the checked `each` iterator over a runtime collection or range. |

The closure expression or partial arguments run first, then the remaining
operands left to right, including on an empty sequence. Each iteration
evaluates its element once. Inline transforms expand to a fold bounded by
the inline slot limit. Use `reduce_each` for larger dynamic inputs. Normal
capacity, Unicode, ownership, borrow, depth and expansion limits apply.
Capturing a value gives no permission to copy an owner or extend a loan.

## Evidence and compatibility

Only calls with statically resolved dependencies enter the canonical graph.
No code pointers or lexical environments enter the ABI. There is no new query
or canonical expression format. Ordinary verification requires explicit
proved assumptions for every direct call, including all dispatch alternatives.
A lambda is checked in place. Updating a target invalidates implementation
consumers through ordinary call edges. A changed environment layout is
tracked through the same signature and type edges as a match. See
`api.callbacks` for strict evaluation, proof composition and cache replay.
