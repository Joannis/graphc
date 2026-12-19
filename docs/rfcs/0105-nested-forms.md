# RFC 0105 — Structured forms in expression operands

## Decision

Allow a [block or match](0062-structured-flow.md) and
[higher-order calls](0084-callbacks.md) wherever an ordinary expression
is expected in a function body. A block's early exit still returns to
its enclosing expression. For example, an operation can consume a mapped
sequence in just one branch of an ordinary conditional.

```json
["if", ["arg",0],
  ["map", ["lambda", ["item"], ["add", ["ref","item"], 1]], ["arg",1]],
  ["arg",1]]
```

Recognize source forms by walking the same operand positions used for
canonical edge collection. Skip attributes, labels, literal data and type
descriptors. Bound the walk by the ordinary expression depth and operation
limits. Retain the canonical checker's diagnostics for malformed operands.

Elaborate the entire body once, including rebasing of source locals over
generated scopes and expansion of batch targets in their ordinary call
positions. Preserve lexical binding, strict argument evaluation, lazy
branch selection, exhaustive matching and inferred effects. A possible
target contributes to checking and invalidation even if an observed call
does not select it. The canonical form is identical to wrapping the body
in a single return block. The stored language, package formats and worker
ABI are unchanged. The specialization source stamp includes the expander.

The [tests](../../tests/Integration/nested_flow.py) compare the direct
and wrapped payloads, mutate a hidden callback, check effects and scope,
and compare worker results with and without cached artifacts.
