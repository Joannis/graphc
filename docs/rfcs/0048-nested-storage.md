# RFC 0048 — Nested storage and streamed execution

Extends [RFC 0047](0047-owned-collections.md). The graph operations below
are shown in the public JSON encoding. `let` evaluates one operand once
and makes it available inside the second operand. `["local",0]` selects
the innermost binding. No mutable name or textual source is required.

## Owned trees

A dynamic vector, record or map value may contain owners. For example
`{"map":["string",{"vector":{"record":{"tag":"string","score":"i64"}}}]}`
stores a string and a vector of records per entry. A record with one or
more owned fields is itself an owner. Its constructor allocates one row
in storage and returns a one-word private ticket. An inline record keeps
its old representation. The 64-lane limit applies to a row of inline fields
and direct child tickets. The graph type depth limit is eight, with an
outer loan permitted around the whole type. Arrays, bounded sequences and
result variants still contain only inline data. Loans and ranges are never
storable fields.

An owned field can come from a forward type reference. Validate the
syntax of composite declarations at creation and determine the final
row widths and ownership against the complete snapshot. A shared type
can visit up to 513 distinct declarations. The expanded descriptor cost
is bounded by 4 MiB, counting repeated fields separately even when they
share a single declaration. This check precedes materialization.

Use `alloc` for empty containers and `record` for initialized records.
`["utf8",bytes]` strictly decodes a byte buffer or slice to an owned string.
An invalid scalar, surrogate, overlong sequence or incomplete suffix raises
`unicode`. `try_alloc` accepts any of these three allocation sites. It
catches failure of the final allocation only. For example, this graph
returns the number of decoded Unicode scalars, or `-1` if storage is short.

```json
["try_alloc", ["utf8", ["input_view"]], ["length", ["local", 0]], -1]
```

- A write transfers an owned child. Use `move` for an existing binding.
  `push` and `put` work on vectors, `insert` works on maps and sets,
  and `["put_field",mutableRecord,"label",newValue]` returns zero after
  replacing a field. `extend` only copies inline items. `get_or` accepts
  inline map values because the fallback is evaluated eagerly.
- An indexed key may be an inline value or an owned string. Strings
  use Unicode scalar equality, including embedded zeroes, with no case
  folding or normalization. `get`, `get_or`, `contains` and `remove`
  can read a string owner or slice by contents. `insert` takes ownership
  of the whole new key, even when replacing an equal one.
- `field`, `get`, `at` and `each` return an immutable loan for any owned
  result. A nested map entry is a one-row view of its dense storage.
  A projection keeps the parent tree live. With an exclusive parent
  binding, `mut` can reborrow a vector item, record field, mapped value
  or the value field of a dense map entry. This suspends the parent's
  binding. No mutable projection can reach an indexed key.
- `sort` orders string keys and elements lexicographically by Unicode
  scalar. `sort_by` can follow a field in an owned record. The original
  in-place heapsort exchanges whole rows and rebuilds the hash index.
  The ordering of equal sort keys is unstable.

For instance, given `arg 0` of type
`{"mut":{"map":["string",{"vector":"i64"}]}}` and a borrowed string
key in `arg 1`, append to the existing group as follows.

```json
["mut", ["get", ["arg", 0], ["arg", 1]], ["push", ["local", 0], 42]]
```

The worker charges the same 48-byte descriptor per owner. The row cost
includes an eight-byte slot per child, in addition to the child's own
descriptor and capacity. The last descriptor word records which row lanes
own children. Block size follows from format and capacity. On replacement,
removal, clearing and scope exit, mark the discarded subtrees and compact
the affected arena suffix once. This follows explicit ownership edges
without tracing roots or discovering garbage. Ticket order and identity
survive relocation. An unsuccessful `try_push`, `try_insert` or fallible
record constructor consumes and releases the incoming children. Existing
contents and capacity survive a failed growth. Drop affects current usage
but never reduces peak usage.

## Transfer and native interfaces

Flat encodings stay unchanged. Bits 24 and 25 of the layout mark an owned
string key and owned value respectively. Kind 6 identifies an owned record.
A nested transfer begins with two big-endian 64-bit words giving row count
(one for a record) and the mask of owned lanes. Each inline lane is a
big-endian 64-bit word. Each owned lane is a big-endian child format,
byte count and exactly that many recursively encoded bytes. The parent
checks the mask, expected types, canonical data, unique keys, full
consumption, host expansion and accounting. The worker enforces format,
size and depth before building its own descriptors. A partial import rolls
back its entire suffix. Both directions retain the 16 MiB transfer limit.

The generated standalone command parses the same nested JSON values.
The native C bridge provides `T_import` for packed nested values,
`T_export` for whole descriptors, `T_at` and `T_get_FIELD` for loans.
Use `graphc_release` only on owners. The bridge checks physical layouts
and overlaps between ancestors and children. As in RFC 0047 native callers
are trusted for valid scalar values, ownership outside calls, disjoint
backing memory and region lifetime. See [native client coverage](../../tests/Integration/nested.py).

## Session protocol

`Runner::stream` accepts an initial state value and a deadline-aware
reader. The graph signature is `(mut<State>, i64, bool) -> bool`, with
exactly the `input`, `memory` and `output` effects and no external calls.
The worker imports one state tree. On each nonempty input chunk it passes
the mutable state, a zero-based chunk number and `false`. Return `true`
to confirm consumption. Returning `false` before EOF is an assertion
failure. At EOF the worker calls the graph at least once with empty
input, page numbers starting at zero and `true`. Return `true` to drain
another page or `false` to complete. Only the borrowed root survives
between activations. Release it and check for zero live bytes on success.

The CLI flags are `run --stdin --stream [--chunk-bytes N] [--lines]`.
Pass the initial state as the sole argument after `--`. The default window
is 4 MiB. Line mode keeps the LF terminator with its row and accepts an
unterminated final row. A row exceeding the window fails. The maximum
input window and per-activation output are each 16 MiB. Each direction
is limited to 1 GiB, with up to 65,536 input chunks and 65,536 drains.
The supervisor may probe one byte beyond the input limit to distinguish
exact end of input from an overrun. It never passes that byte to the worker.

Use `graph.execute` with `args:[state]`, an explicit `input` or
`input_digest` and a `stream` object. Supported fields are `chunk_bytes`,
`lines`, `input_limit` and `output_limit`. Alternatively, supply ordered
pinned references as `stream.fixtures` in place of input. The supervisor
loads each from the selected snapshot. `graph.output` pages the last
successful result by digest. `graph.input` can reuse it if it fits one
snapshot.

The private header's `stream` field is zero for ordinary execution or the
input window size. Stream workers exchange `GCS` frames with the protocol
byte, implementation stamp, phase (pull, drain or complete), page index,
length and staged output. The supervisor responds with `GCP`, protocol
byte, length and the next input, empty on EOF and for acknowledgements.
Integers are unsigned 64-bit big endian. The normal final reply reports
the last Boolean, empty output and arena accounting. Only the parent
opens a private temporary file. Treat intermediate frames as untrusted
staging data. Publish output only after a complete protocol, successful
worker exit, validated receipt and successful flush. A failed operation
discards the file. The graph has no file descriptors, paths or additional
host services. On Linux the filter permits the existing supervisor socket
read for streams as for brokered calls. The launcher's wall deadline
covers the session. A stream worker has a 30-second CPU ceiling and
ordinary execution retains three seconds. Parent buffers, spool, JIT,
stack and I/O windows are outside the graph allocation budget.

## Verification and compatibility

Nested sampled arguments use generator 4 with separate 65,536-word
streams per tree and at most two rows per nested container. Property
evaluation borrows immutable host values. It cannot observe arena tickets.

Call-free fresh-arena contracts can model inline-key local maps and sets.
Each potential entry is a packed symbolic row. A lookup scans the live
dense prefix, including all earlier conditional writes. Insert overwrites
an equal key or appends after checking growth.
Remove fills a hole from the last row. Up to 64 potential insertions can
be searched. Bounded local `each` can follow a conditional length. Sorts
use an exact expansion of the runtime heap construction, child selection,
tie rules and extraction, including field payloads. Charge all paths to
the formula budget. For finite floating-point values the ordering key
flips the sign bit of nonnegative values and complements every bit
of negative values at the declared precision. SMT exports use `bvnot`
for that complement. Require a conservative bound of at most 32 rows
before sorting. A copy with an unknown length can prevent the checker
from establishing that bound. The proof model excludes nested owners,
UTF-8 conversion and whole stream sessions. Unsupported proofs fail
closed. Fresh-arena obligations retain their scope and remain ineligible
as callee summaries or equivalence premises.

Semantics 14, object ABI 9 and worker protocol 11 require a matched rebuild.
Update type, module, MLIR, IR, object, contract, equivalence, SMT and test
queries to 8, 5, 6, 6, 5, 9, 3, 8 and 9 respectively. The public JSON
protocol, graph encoding and SQLite schema remain compatible.

The [acceptance test](../../tests/Integration/group_jsonl_test.py) compares
all serialized bytes for 819,200 records across 512 keys in 100 MiB with
`--extended`. It checks cold, warm and uncached results, different chunk
boundaries, malformed data and insufficient budget. The [example](../../examples/group_jsonl.py)
accepts exactly the literal field names `"key"` and `"value"` in either
order, optional JSON whitespace within the line, JSON string escapes for
the key and signed 64-bit decimal integers. It rejects leading zeroes,
extra members, invalid UTF-8, unpaired surrogates and integer overflow.
