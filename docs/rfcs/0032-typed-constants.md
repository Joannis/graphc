# RFC 0032 — Typed graph constants

[RFC 0040](0040-constant-layouts.md) extends these rules to shared type
references and checks unused declarations as well as direct reads.

Executable semantics version 6 adds immutable shared data. Keep small,
private values directly in a function with `literal`. Use a constant
when a value should have its own logical identity, revision and readers.

## Data and expression

Create a `constant` with this payload and no outgoing edges.

```json
{
  "format": "graphc.constant/1",
  "resources": {
    "type": {"array":"i64","length":3},
    "value": [2,3,5]
  }
}
```

The two objects have exactly the fields shown. Use any
[structural type](0016-structural-values.md) with its corresponding
value, within the existing 64-slot limit. The `resources` projection
covers both type and value. Metadata, including a display name, can
change independently. `graph.create` and `graph.mutate` validate the
reserved `graphc.constant/` namespace. The low-level generic graph still
supports opaque constants, including [fixtures](0030-fixtures.md).
Only a well-formed typed constant can supply an executable value.

In a function body, `["const","<UUID>"]` resolves the selected snapshot's
binding. A read has no runtime effect. A function derives one `resources`
edge per distinct constant in addition to its `implementation` edges
for calls. The checker verifies the exact edge set, including in an
imported program. A data reference cannot count as a call for an
integration test. A component includes its functions' constants once and
omits other consumers. Reading a fixture as a typed value or a typed
constant as a fixture fails.

For C++ use `makeConstant(id, type, value, metadata)`. For agents,
`graph.describe` with topic `constant` returns a ready-to-stage `change`,
a `read` expression and an array `lookup`. `graph.expressions` can filter
by the constant's `target`. The operand path ends at the read. The UUID
and the value's internal slots are data, outside the expression tree.

## Compilation and evidence

The source revision encodes the constant's UUID. `type_check` also
records the constant's full revision, covering its kind, format, fields
and absence of edges. Its typed tree stores the UUID, type and canonical
scalar lanes of the resolved value. Reads and local literals use the same
MLIR materialization and SMT encoding. This representation requires no
new runtime memory capability or ABI.

[RFC 0036](0036-shared-layouts.md) supersedes this recipe with model 3.
[Validation summaries](0013-function-index.md) originally used version 2 of the
`types` and `objects` models. Both use a program digest in the
`function-inputs` domain over this GCV1 value.

```text
[1, hex(functionNodeSet), hex(constantNodeSet)]
```

The node sets cover all functions and all constants, respectively. A
parent's successful summary establishes the previous kind of every
target and exact edges. For each changed constant, include all current
direct function readers by their resource edges. Newly introduced
references are already covered by changed functions. An unrelated
constant or fixture edit may require checking the changed bindings.
It requires no new compilation of unaffected functions. Trace validation
still applies to every test, formal obligation and reproduction.

Changing existing constant semantics requires specification access.
`graph.preview` marks the resource change and identifies its readers
with `constant_value`. Recheck every affected implementation against its
contract. A proof may reuse a callee's unchanged statement once that
callee has re-established it. Test predicates, preconditions,
postconditions and loop invariants cannot use `const`. Keep their
expected values independent of the data under test.

## Example and limits

[The CRC-32 example](../../examples/crc32.py) uses a 16-entry table and
processes two nibbles per byte. The reflected polynomial and initial
and final complements follow [RFC 1952, appendix 8](https://www.rfc-editor.org/rfc/rfc1952.html#section-8).
The helper's contract compares the lookup against four bit transitions
for every 32-bit input word. The entry proof checks access safety and
32-bit accumulator and result bounds by induction. It does not specify
the checksum of every input stream.

[The integration test](../../tests/Integration/crc32_test.py) changes one
entry without changing any function revision. It checks the resulting
counterexample, replay, isolation and recovery. It also transfers a signed
component, compares evidence with a fresh run and checks both generated
executables against Python's `zlib.crc32`. To include the full 16 MiB
input, run the following command.

```sh
python3 tests/Integration/crc32_test.py --bin build/release --extended
```

Each reader embeds its resolved data. Sharing expensive dynamically sized
storage or loading mutable global state requires a different design.
