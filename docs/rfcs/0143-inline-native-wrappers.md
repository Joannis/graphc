# RFC 0143 — Bind native entry points to checked inline GraphC wrappers

## Decision

Semantics 20 adds two optional function payload fields. Both participate
in node identity and package feature detection. Existing packages without
these features retain their release pins.

* `inline: true` selects a nonrecursive GraphC function that directly
  dispatches an external operation. An ordinary call to the wrapper has
  the usual typed arguments, effects, grants, ownership and result.
* `failure: "false"` marks a fallible Boolean. `failure: "status"` or
  `"error"` selects an i64 field of a record. Zero denotes success. The
  annotation belongs to the public signature and its ABI, effect and
  contract fingerprints. A Result already identifies its error variant.

A native operation in a checked binding has a `wrapper` object.

```json
{"format":"graphc.wrapper/1","function":"sys.clock.wall_ms","inline":true,
 "outcome":"result","calls":["clock_gettime"]}
```

All operations in the binding must participate once any does. `calls`
is a sorted, unique list of up to 256 C identifiers, including the
applicable failure and cleanup paths. `outcome` agrees with the GraphC
wrapper signature and the native operation's ownership.

| Outcome | Required interface |
| --- | --- |
| result | Returns a Result |
| status | Returns a record with an annotated status field |
| handle | Creates an owned ticket or fails the activation |
| release | Retires the ticket and returns a fallible Boolean |
| infallible | Returns an ordinary value and supplies an explicit `reason` |

Handle creation and release must directly forward the provider reply and
all positional arguments. A successful replay of a close cannot justify
replacing the actual return value with true.

For each operation the package checker and the final link walk actual
dispatch sites. Only one function identity with the declared name and
inline marker may dispatch it. This includes raw calls added by a
consumer. Contract selection still depends on the reviewed release or
launcher-supplied object and the capability table. Metadata alone conveys
no authority to call an adapter. Old unannotated contracts remain
available under explicit trust without claiming wrapper checks.

A transport can add `wrappers` of format `graphc.transport-wrappers/1`.
Its `callbacks` maps every ABI slot to `calls` and a nonempty `failure`
description. The callbacks run in the native service host. They have no
GraphC dispatch site. Native error reporting, the completeness of C
annotations, effects and ABI behavior remain adapter assumptions.

## Lowering and cache boundaries

Materialization reads the inline marker through the resource facet and
requests the exact typed bodies only for marked callees. It evaluates
arguments once in caller order. It installs new bindings, a reduced
call-depth budget, ownership cleanup and the callee's original guard and
dispatch site identities. The containing activation supplies synchronous
scratch space. Standalone wrapper entries remain callable. Native code
runs across the worker ABI with the same grants.

The closure rejects cycles of inline edges, nesting beyond eight levels,
more than 128
distinct wrappers or over 16 MiB of serialized checked bodies. Expanded
wrapper occurrences cost at most 131,072 result slots and 4 MiB of literal
data per compiled function. Both production and reproduction use this
path. A cycle through an ordinary call retains the runtime call-depth
guard. MLIR query 12, object query 6 and the target identity identify the
new lowering. The object catalog follows inline edges transitively,
including changes to constants and layouts and removal of the marker.
Propagation stops after rebuilding the first ordinary caller unless that
caller's public interface changed.

## Cleanup

In a `using` or `lease` failure arm, `[outcome]` references the pending
non-owning return. Check it explicitly when both the body and cleanup can
fail. An owner already dropped on the failed path cannot be recovered.
[RFC 0145](0145-required-failure-handling.md) extends the form with an
explicit move or drop of a saved owner.
Application obligation summary 3 accepts a saved Result propagated on
one path and handled on another. It checks the success path of an
assertion under its guard and retains the guard's information-flow labels.
A failed assertion ends the activation and supplies no cleanup evidence.

## Validation

The catalog regression changes a nested wrapper dependency and compares
fresh and warm objects. Integration tests exercise malformed declarations,
raw call bypass, both success and failure across the worker boundary,
and translation validation of the containing object on all CPU targets
at both optimization levels. The translation proof stops at the provider
ABI. It makes no claim about the C implementation.
