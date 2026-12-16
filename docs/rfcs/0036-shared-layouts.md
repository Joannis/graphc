# RFC 0036 — Shared type definitions

[RFC 0039](0039-composite-layouts.md) extends these rules to nested declarations.

Semantics 8 allows several functions to use a single structural type
definition. A consumer stores the definition's logical UUID. Each
snapshot supplies the immutable revision to check, prove and compile.

## Authoring

Create a `type` node with this payload.

```json
{"format":"graphc.type/1","layout":{"record":{"x":"i64","y":"i64"}}}
```

The `layout` is one concrete [structural descriptor](0016-structural-values.md).
The definition has no dependencies. The `graphc.type/` namespace is
reserved. Opaque type nodes, including cyclic graph data, remain legal
in the general graph. They cannot provide an executable by-value layout.
A declaration's name is metadata. Changing its existing layout requires
specification access.

In function parameters, results and the type positions of `literal`,
`ok` and `error`, use `{"ref":"<UUID>"}`. It can appear inside an array,
record or result descriptor. For example, the following signature uses
a [batch-local reference](0034-batch-references.md).

```json
{
  "params":[{"array":{"ref":"$point"},"length":4}],
  "result":{"ok":{"ref":"$point"},"error":{"enum":["empty","invalid"]}}
}
```

Each reference expands to the selected concrete shape. The slot count
and depth limits apply after expansion. Two equal shapes are assignable,
including ones with different definition UUIDs. This does not enforce
nominal identity, units or coordinate frames. Definitions themselves,
constants, public export descriptors and verification predicates still
use concrete descriptors. In particular a public declaration pins a
shape independently of the implementation's current definition.

The C++ API provides `makeType`, `typeRef` and `functionNode`. Use
`readSignature(snapshot, id)` for a resolved interface and effects,
or `readSignature(context, id)` inside a tracked query. Standalone
`Type::parse` and `Signature::fromPayload` without a resolver reject
references. An extracted helper's new interface describes the concrete
shape at extraction time. Its body retains any explicit type references.

## Dependency and query identity

A function derives one `layout` edge per distinct definition it mentions.
The checker verifies the exact edge set, including calls and constants.
The `type_layout` query checks the complete revision, node kind, format,
descriptor and absence of edges. Its output is the GCV1 descriptor.
The query is eligible for signed exchange. Older readers reject a manifest
containing a built-in query name they do not recognize.

The function's local ABI fingerprint covers the declaration as written.
Its resolved ABI additionally depends on all type definitions in the
interface. A direct caller reads the callee's ABI and effects plus the
queries for the interface's referenced layouts. It does not need to
inspect references used exclusively inside the callee body. Contracts,
tests, exports, C headers, standalone drivers and the execution worker
all use the resolved signature. Exported object manifests contain the
concrete interface so a consumer need not open the database.

The [whole-program summaries](0013-function-index.md) use model 3 for
both `types` and `objects`. They add `type_layout` before `type_check`
in their recipe lists. The `function-inputs` digest covers the GCV1 array

```text
[2, functionsDigestHex, constantsDigestHex, typesDigestHex]
```

The type node set includes opaque types. On a type revision change,
schedule each direct function reader plus the callers of any reader using
that definition in its signature. Apply ordinary red-green validation to
these candidates. A caller of a caller sees a change only when its own
observed inputs change. This rule relies on explicitly declared signatures
and separate compilation. A changed signature in MLIR can still produce
identical machine bytes when the target ignores unobserved return fields.

## Agent and verification behavior

- `graph.describe` with topic `layout` returns a ready-to-stage example.
  `graph.query` returns the declaration under `interface`, its expanded
  shape under `resolved_interface`, or a type's descriptor under `layout`.
- `graph.explain` on a shared type inspects its `type_layout` query.
  `graph.verify` on that type checks the declaration alone. A full
  verification checks every shared definition, all functions and all
  selected obligations. The `checked` count includes these definitions.
- `graph.preview` labels affected readers with `shared_layout` and
  direct callers with `call_interface`. An edit that leaves an old caller
  ill-typed can be staged for further repair. The commit gate rejects it.
- A [component](0025-components.md) carries the definitions referenced
  by its functions once. It excludes unrelated users of the same layout.

See [points.json](../../examples/points.json), [invalidation tests](../../tests/Invalidation/Layouts.cpp)
and the [MCP, native and signed transfer checks](../../tests/Integration/layouts.py).
