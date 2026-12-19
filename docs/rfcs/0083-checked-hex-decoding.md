# RFC 0083 — Checked hexadecimal decoding

## Interface

`std.encoding@2.2.0` adds `hex_decode_checked`. The semantic capability
is `encoding.hex_decode_checked`. It has the `memory` effect and this
signature.

```json
{
  "params": [{"view": "string"}],
  "result": {"record": {
    "data": "bytes",
    "status": {"enum": ["ok", "odd_length", "invalid_digit"]}
  }}
}
```

The [owned record](0048-nested-storage.md) keeps the byte buffer and
its status together. GraphC Result arms hold inline values. Callers
can [match the status](../../examples/stdlib/checked_hex.json) and
borrow the bytes while the record is live.

## Behavior

1. Return `odd_length` for an odd scalar count, even if a digit is invalid.
2. Check both scalars of each pair against the same ASCII predicate used
   by the `hex_value` precondition. A failed check returns `invalid_digit`.
   Both errors carry empty bytes. In particular, `00x0` exposes no prefix.
3. Only the valid branch calls `hex_decode` on the same immutable view.
   Return `ok` with its exact bytes. Empty text yields `ok` with empty bytes.

The validator and decoder each use at most 16,777,216 pair iterations.
The usual worker, transfer and arena limits still apply. The two error
statuses cover malformed text. Resource exhaustion remains a diagnostic.

## Compatibility

Keep all earlier recipes, export descriptors and assertion behavior.
An existing lock selects its original release. The new recipe uses
ordinary graph operations and requires no change to query versions,
worker frames or stored data. The [standard library suite](../../tests/Integration/standard_library.py)
checks release digests, both positions of every ASCII character, Unicode
rejection and agreement between warm and uncached execution.
