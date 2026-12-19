# GraphC standard library

The standard library consists of eleven independently versioned packages.
Applications can lock a subset, verify it locally and run it offline. A
standard library call has the same typed arguments, effects and stable
UUID as a call to any other installed function.

See [semantic discovery](semantic-library.md) to request an operation by
type and guarantee, inspect evidence and compose calls. Each public
function in the 2.x packages has separate capability, specification,
implementation, evidence and applicability records. Only proved predicates
establish formal laws.

Use [invocation bounds](semantic-library.md#check-a-programs-resource-bounds)
to select an implementation under size, memory or work constraints.
The [two-word writer](../examples/stdlib/bounds.py) composes two calls
to the buffered big-endian writer and proves their output and shared peak
storage under one budget.

## Build and inspect

For a new project, `graphc init` builds the local catalog and installs all
eleven packages at reviewed versions. Start [`graph-mcp`](agents.md#project-discovery)
in that project. Use the individual commands below for a custom selection.

```sh
cli=build/dev/graphc
work=$(mktemp -d)
db="$work/report.sqlite"
"$cli" stdlib list std.json
"$cli" stdlib build "$work/catalog" --config "$work/sources.json" --jobs 3
"$cli" package resolve --packages "$work/sources.json" \
  --manifest examples/stdlib/report.json --out "$work/report.lock"
"$cli" package install "$db" --packages "$work/sources.json" \
  --locked "$work/report.lock" --policy tested --allow-spec-changes
"$cli" apply "$db" --policy tested --allow-spec-changes < examples/stdlib/group_jsonl.json
"$cli" call "$db" graph.packages --args '{"name":"std.json","verbose":true}'
```

The CLI builds the catalog with the matching execution worker. The
`tested` policy requires a unit test per function and checks the attached
contracts and sampled tests. An individual test pass covers its own inputs.
A proved contract covers its stated domain. Inspect the exported contract
pins before depending on a guarantee. Source configuration authorizes
artifact lookup only. A graph cannot grant itself access to a provider.

For an existing installation use `graphc package update` with `--preview`
and inspect the compatibility checks. Apply with `--if-review DIGEST`.
The [full example](../README.md#group-a-json-lines-stream-by-string-key)
uses only `std.collections` and `std.json` directly. Use
`graphc stdlib list` without a package name to see all available release
descriptors. Select only direct dependencies' public UUIDs in calls.

The catalog contains both release lines. Existing 1.x locks retain their
original artifact digests. Use `^2.0.0` to request the semantic releases.
The new public contract pins for `std.math` and `std.time` change their
export descriptors. To migrate an application using these packages, install
the new dependencies in a fresh store and verify the consumer against them.
Ordinary updates still require the original public descriptors.
`std.encoding` 2.1.0 preserves every descriptor from 2.0.0, and 2.2.0
adds only `hex_decode_checked`.

## Operation families

| Package | Behavior |
| --- | --- |
| `std.collections` | Search, lower bounds, stable range filtering, scaling, reversal, deduplication, integer sorting, grouping string keys and sorting nested groups. |
| `std.string` | Unicode scalar counts and equality, linear substring search, prefix and suffix tests, slicing, split and join, whitespace trimming, ASCII case changes, signed decimal parsing, formatting and streaming. |
| `std.encoding` | Strict UTF-8, paired hexadecimal digits, and standard padded Base64 with canonical pad bits. |
| `std.json` | Parse and inspect JSON documents, compact lexemes, decode scalar tokens, serialize arrays and objects, and group JSON Lines. |
| `std.math` | Signed arithmetic with overflow guards, absolute value, clamping, greatest common divisor, extrema, checked sum, mean and population variance. |
| `std.io` | Page size, input snapshots, staged output, streaming copy, and bounded file reads and writes through explicit capabilities. |
| `std.time` | Checked nanosecond durations, Unix seconds plus nonnegative fractional nanoseconds, timestamp arithmetic and an external clock. |
| `std.testing` | Assertions for scalar, text, byte and sorted values, repeatable integer samples and first failing case lookup. |
| `std.net` | Typed TCP listener and peer actions and a serial service lifecycle. |
| `std.http` | HTTP/1.1 request framing, header lookup, routing, URL decoding, binary bodies and response writers. |
| `std.resource` | Ticket counts, pool admission, connection reuse and service action lifetimes. |

Collection arguments use [ownership and loans](rfcs/0047-owned-collections.md).
For example, `filter_range` borrows its source and returns a fresh vector.
`sort` consumes an owned vector and returns the sorted owner. `sort_group`
borrows a map exclusively for a single in-place sort. Inline and dynamic
types have distinct signatures. String indices count Unicode scalars and
preserve normalization distinctions. `string.split` takes the delimiter's
scalar number and retains empty fields. `parse_i64` accepts an optional
minus and 1 to 19 digits. Arithmetic guards reject overflow, including
an overflowing partial sum. The integer mean uses that checked sum.
Variance uses a one-pass binary64 update and can incur rounding error.

The 2.2 releases add six operations. `collection.first_below` finds the first
element smaller than the threshold or returns the vector length.
`string.ascii_prefix` counts leading ASCII scalars for strings of at most
16,777,216 scalars. Both use induction over the input and quantify over the
entire preceding prefix. The other four form the [verified ID file
program](semantic-library.md#prove-a-multi-input-program).

In 2.4, `math.min_index` and `math.max_index` return a proved witness
position for nonempty vectors. `collection.index_of` proves the first match
or absence. `collection.is_sorted` proves that acceptance implies adjacent
order. `time.seconds`, `time.milliseconds` and `time.microseconds` check
the representable interval and establish exact nanosecond results on it.
Use the matching `std.testing` 2.4 release when upgrading `std.collections`.
Its sortedness assertion pins the stronger public descriptor.

The 2.3 releases of `std.collections` and `std.math` expose seven
[generic declarations](../stdlib/generics.py). Both three-element sorting
networks, first-below search, minimum, maximum and clamp accept integer
element types. `collection.get_or` returns a selected element or its
fallback for an out-of-range index. It accepts a variable array length
and copyable inline elements, including records without floating-point
fields. See [the proof rule](rfcs/0053-semantic-generics.md).

The fixed-size array specializations include three-element sorting
networks, a four-word modular sum for generic CPUs, ARM64 and x86-64, and
two big-endian u16 output strategies. The buffered writer needs a fresh
arena with at least 50 bytes. The direct writer uses no arena storage.
See [their typed definitions](../stdlib/specializations.py) and the
[writer contracts](../stdlib/encoding.py).

## Decode untrusted hex text

Use `std.encoding.hex_decode_checked` from `std.encoding@2.2.0` for input
that may be malformed. It borrows a string and returns an owned record.
Check `status` before using `data`. Empty input is valid.

| Input | `status` | `data` |
| --- | --- | --- |
| `"00aBff"` | `ok` | `{"hex":"00abff"}` |
| `""` | `ok` | `{"hex":""}` |
| `"abc"` | `odd_length` | `{"hex":""}` |
| `"00x0"` | `invalid_digit` | `{"hex":""}` |

Length is checked first, in Unicode scalars. Only ASCII `0-9`, `A-F` and
`a-f` are accepted. The [example caller](../examples/stdlib/checked_hex.json)
matches all three statuses and emits bytes only on success. The original
`hex_decode` still raises an `assertion` for malformed text. See
[RFC 0083](rfcs/0083-checked-hex-decoding.md) for limits and compatibility.

## Documents and streams

`json.parse` takes a string view and validates exactly one value with at
most 256 nested containers. Its flat token vector has integer fields
`start`, `end` and `depth` plus an enum `kind`. A token occupies the
half-open scalar span `[start,end)` of the original text. The opening
and closing delimiters of a container share its depth. The root is at
depth zero. Whitespace between tokens has no entry. The token kinds are
`null`, `true`, `false`, `number`, `string`, `object_open`, `object_close`,
`array_open`, `array_close`, `comma` and `colon`.

`compact` removes inter-token whitespace, preserving numeric spelling,
escapes, duplicate keys and member order. `member` selects the first
decoded key match and `element` selects a zero-based array item. Both
return the original value text and reject a missing selection.
`parse_string`, `parse_i64` and `parse_bool` consume single tokens.
`quote`, `serialize_strings` and `serialize_object` encode text values.
`array_from_json` and `object_from_json` accept already encoded values,
validate each independently and preserve the nesting limit. The parser
rejects invalid numbers, control characters, escapes and unpaired surrogates.

`parse_document` consumes an owned string and keeps the original text
and tokens together. `validate_user` checks the token spans against the
source and accepts exactly an `id` (signed 64-bit integer) and a `name`
(string). Both member orders are supported. These functions have worker
tests. The file-to-record example has no universal schema theorem.

The JSON Lines API accepts a specific two-member record schema. With
`--stream --lines`, pass each page to `ingest_groups` with an exclusive
group map. During draining, sort the map once, then sort and emit each
group. The entire input need never reside in the graph arena.

## TCP and HTTP

[`std.net`](../stdlib/net.py) returns typed actions. The
[standalone service](rfcs/0057-tcp-services.md) validates and executes
them against one listener grant. The seven action constructors have
contracts on the returned fields. `net.advance` handles default event
transitions so a service can focus on the request. Graph tests run the
same handler on a supplied event and input without opening sockets.
See the [upgrade instructions](upgrade.md#add-tcp-and-http-to-an-existing-project)
to add the packages to an older project.

[`std.http`](rfcs/0058-http.md) also works independently on byte views.
`http.parse` accepts one message with a decoded body limit from zero
through 1 MiB. `http.read_request` uses the input snapshot. A result
status of 0 requests more bytes, 200 gives offsets into the original
bytes and other statuses describe an HTTP error. Use `http.header`,
`http.route`, `http.path`, `http.query` and `http.body` with that
snapshot. Routes compare the raw path before percent decoding.

`http.respond` serializes a body with its byte length and supports
HEAD. Use `http.response_head` for a static template, or
`http.begin_response`, `http.write_header` and `http.finish_headers`
for custom fields. The [example server](../examples/web_server.py)
combines these packages with `std.string` for a decimal counter.

## Files and time

The [example provider](../examples/stdlib/provider.py) creates grants for
selected regular files or the Unix clock. For example, generate a read and
clock configuration with the following command.

```sh
python3 examples/stdlib/provider.py --read input.bin --clock > grants.json
```

Use `--write FILE` only to authorize modifying an existing file. Pass
`--capabilities grants.json` to the launcher. `io.read_at(offset,count)`
and `io.write_at(offset,bytes)` transfer at most 8192 bytes using up to
256 calls with 32-byte blocks. A short read ends the operation. A short
write fails. Live writes can remain visible after a later failure. The
graph supplies neither an executable nor a path. `time.now_unix_ns` uses
the `time.unix_ns` grant. Use `--record NEW_FILE` to capture live replies
and `--replay FILE` to reproduce them without invoking the provider.
See [external calls](rfcs/0044-external-calls.md).

## Testing and implementation

The [decimal round trip](../examples/stdlib/roundtrip.json) requires
`std.string` and `std.testing`. It uses a library assertion, a boundary
test and GraphC's seeded 256-case property suite. The `testing.samples`
helper produces a deterministic wrapping integer sequence for repeatable
cases. It has no randomness or security guarantee.

See [the sources](../stdlib/), [packaging and proofs](rfcs/0050-standard-library.md),
and [integration checks](../tests/Integration/standard_library.py).

## Resource lifetimes

Inspect `graphc stdlib list std.resource`. Version 2.1 exports five pure
functions. They operate on observations supplied by the caller.

| Function | Contract |
| --- | --- |
| `can_acquire(live, limit)` | True for 0 ≤ live < limit ≤ 64. |
| `after_retain(live)` | Add one for counts 1 through 63, otherwise return −1. |
| `after_release(live)` | Subtract one for counts 1 through 64, otherwise return −1. |
| `reusable(healthy, reset, transaction_pending)` | Require health, successful reset and no pending transaction. |
| `current_action(event, action)` | Compare a proposed TCP action against the service event and its current listener and peer. |

The [service template](rfcs/0071-service-action-lifetimes.md) checks
`current_action` before returning. The supervisor still validates the
live descriptor, task, output and grant. The pure predicates neither
inspect descriptors nor change reference counts.
Only a granted native operation can issue a ticket. See the
[agent guide](agents.md#manage-native-resources) for checked cleanup.
Existing standard project locks keep their dependency selection. Add
`std.resource` explicitly when adopting these helpers in an older project.
