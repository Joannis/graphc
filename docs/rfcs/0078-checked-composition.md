# RFC 0078 — Checked composition and recovery

## Decision

`stdlib.compose` accepts a `recovery` field on a dataflow request with
a concrete Result output. Supply a [checked application policy](0072-application-obligations.md).
The planner merges pinned native rules, rejects conflicts, generates
ordinary typed control flow and runs both the resource and obligation
checks on the complete wrapper. The first failing path reports its
outstanding obligations. Replaying a selection checks the same rules.

For example, the following schedule requires the first quotient to be
two before using it as a denominator. The third call must succeed on
both paths. A failed integer status becomes the error value.

```json
{
  "params":["i64"],"output":{"ok":"i64","error":"i64"},
  "recovery":{"format":"graphc.obligations/1","operations":{}},
  "steps":[
    {"capability":"math.divide","args":[["arg",0],["literal","i64",1]],
     "expect":2,
     "defer":{"capability":"math.divide",
              "args":[["literal","i64",1],["literal","i64",1]],"expect":1}},
    {"capability":"math.divide","args":[["literal","i64",10],["step",0]]}
  ]
}
```

* An intermediate Result branches on its tag. Later steps receive its
  success payload. Propagate its error or map it to an explicit `error`
  literal of the requested error type. A Boolean with `error` requires true.
  An integer `expect` declares the exact success code. An explicit `error`
  can replace a failed integer code. No convention is inferred from names.
* Ordinary values must have a consumer or a declared outcome. Status
  obligations on native Booleans still require an actual branch. The
  selected output is the final ordinary call's success value.
* `defer` takes one step selector, subject to all ordinary eligibility
  rules. Without `args` it receives the associated value. Its arguments can
  only refer to that step, the preceding prefix, entry inputs and literals.
  A Result registers its cleanup upon success. Other calls register after
  the attempt, even before checking an integer or Boolean status. This
  accommodates statement preparation which always enters a cleanup scope.
  Conditional acquisitions and conditional cleanup calls are rejected.
* On every normal exit run all registered calls exactly once, in reverse
  order. Branch on every cleanup outcome, preserving the first error,
  including when later cleanup fails. A guard trap, timeout or provider
  failure may abort the invocation. No rollback or retry is implicit.

## Identity and trust

Expand the deferred steps into a suffix with decreasing zero-based
`cleanup_for` indices, selecting the last ordinary call with `result_step`
when a suffix exists. The eight-call limit includes the suffix. A saved
region result stays live while cleanup runs. Check site order, budgets,
callee domains and proof requests on the generated code. The structural
checker establishes compliance with the declared protocol. Only a
verified wrapper theorem establishes the corresponding postcondition.

Use `graphc.resolution/5`, entry domain `library/checked-flow/1` and
`library_resolution` version 5. Pin the effective obligation document,
normalized steps, evidence and wrapper. Existing schedules retain their
format and identity. Changing a status convention changes the selected
program. No new runtime or cache storage format is required.

A checked resolution in an application requires the selected entry and
the same effective application policy. The launcher must still approve
native bindings, supplemental rules and runtime grants. Detached native
links also check the selected entry and policy. A transcript cannot
authorize an adapter. Application verification checks the launch
policy against resolution pins and enforces the application unit coverage
requirement independently. Draft inspection enforces the launcher's
coverage requirements without adding the publication requirement.

See [the SQLite integration test](../../tests/Integration/checked_composition.py)
and [Rally query](../../examples/rally_query.py) for failed statements,
cleanup error precedence, reproducible builds and offline replay.
