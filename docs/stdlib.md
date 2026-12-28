# GraphC standard library

The standard library consists of eleven independently versioned packages.
Applications can lock a subset, verify it locally and run it offline. A
standard library call has the same typed arguments, effects and stable
UUID as a call to any other installed function.

See [semantic discovery](semantic-library.md) to request an operation by
type and guarantee, inspect evidence and compose calls. Each public
function in the 2.x and 3.x packages has separate capability, specification,
implementation, evidence and applicability records. Only proved predicates
establish formal laws.

Use [invocation bounds](semantic-library.md#check-a-programs-resource-bounds)
to select an implementation under size, memory or work constraints.
The [two-word writer](../examples/stdlib/bounds.py) composes two calls
to the buffered big-endian writer and proves their output and shared peak
storage under one budget.

## Build and inspect

For a new project, `graphc init` builds the local catalog and installs all
eleven packages on the checked 3.x line. Start [`graph-mcp`](agents.md#project-discovery)
in that project. The following custom selection uses the original 2.x
JSON Lines example and its matching manifest.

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

Existing 1.x and 2.x locks retain their original artifact digests. To
migrate, request `^3.0.0` for direct standard dependencies in a fresh
store, inspect the changed signatures, update callers and verify them.
Ordinary package updates still require the original public descriptors.

## Checked results

The 3.x packages report recoverable errors through GraphC's ordinary typed
Result. For example, `math.divide(0, 3)` returns `{"ok":0}` and
`math.divide(3, 0)` returns `{"error":"division_by_zero"}`. Propagate a
Result with `try`, return it intact or branch on `is_ok` before projecting
the active arm. For a multi-stage plan, include
`"recovery":{"format":"graphc.obligations/1","operations":{}}` in
`request`. The [ID file example](semantic-library.md#prove-a-multi-input-program)
checks each intermediate result and propagates errors.

| 3.x operation | Outcome |
| --- | --- |
| `math.abs`, `checked_add`, `checked_sub`, `checked_mul`, `gcd`, `sum` | Signed result or `overflow`. An empty sum succeeds with zero. |
| `math.divide`, `math.clamp` | Division checks zero and overflow. Clamp rejects an `invalid_interval`. |
| `math.min_of`, `max_of`, `min_index`, `max_index`, `mean`, `variance` | Empty data gives `empty`. Mean also checks partial sums for overflow. |
| `collections.index_of`, `first_below`, `string.find` | Zero-based position or `not_found`. |
| `collections.lower_bound`, `sort_group` | The insertion position can equal the length. Reject `unsorted` input or an `invalid_index` for group sorting. |
| `string.parse_i64`, `json.parse_i64`, `json.parse_bool` | Invalid grammar gives `invalid_syntax`. Integers also check the signed range. |
| `time.seconds`, `milliseconds`, `microseconds`, `after`, `between`, `from_unix` | Checked nanoseconds. Fractional nanoseconds must be in 0 through 999,999,999. |
| `testing.first_failure` | First failing index or `all_passed`. |

Use the following recoverable forms with an exclusive final argument.
They append to the existing contents, return the number of new elements
and leave the destination intact on an error, including `insufficient_memory`.
Each takes the source arguments of the strict operation, with text or
bytes borrowed for the duration of the call.

| Package | Operations ending in `_checked` | Destination |
| --- | --- | --- |
| `std.encoding` | `hex_decode`, `base64_decode`, `utf8_decode` | Bytes for hex and Base64, text for UTF-8 |
| `std.io` | `read_text` | Text |
| `std.string` | `substring` | Text |
| `std.collections` | `scale`, `filter_range` | Integer vector |
| `std.http` | `url_decode` | Bytes |
| `std.json` | `parse` | Token vector |
| `std.json` | `compact`, `unescape`, `parse_string`, `member`, `element` | Text |

For example, `json.member_checked` distinguishes malformed syntax, an
excessive nesting depth, the wrong root kind, an absent member and lack
of memory. A selected JSON null value appends the four characters `null`.
The original owner-returning forms fail the invocation on invalid input.
Check the execution report for invocation failures even when returning a
Result. They include assertion failures, worker limits and grant denial.
See [RFC 0144](rfcs/0144-checked-standard-library.md) for limits and trust.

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

The 2.2 releases added six operations. The old `collection.first_below` found
the first element smaller than the threshold or returned the vector length.
Use `collection.prefix_at_least` in 3.x when a prefix count is desired.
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

The 2.3 releases of `std.collections` and `std.math` introduced seven
[generic declarations](../stdlib/generics.py). Both three-element sorting
networks, first-below search, minimum, maximum and clamp accept integer
element types. In 3.x use `prefix_at_least` and `clamp_ordered` for
the corresponding generic families. `collection.get_or` returns a selected element or its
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

In 3.x `std.encoding.hex_decode_checked` borrows a string and appends to
an exclusive bytes destination. The [example caller](../examples/stdlib/checked_hex_v3.json)
uses `try_alloc` for the buffer and `try` to propagate a decoding failure
before emitting anything. Empty input is valid.

```sh
cli=build/dev/graphc
work=$(mktemp -d)
db=$("$cli" init "$work" --jobs 3 | jq -er .database)
entry=$("$cli" apply "$db" --policy tested --allow-spec-changes \
  < examples/stdlib/checked_hex_v3.json | jq -er .refs.decode)
jq -nc --arg id "$entry" '{id:$id,inputs:[["00aBff"],[""],["abc"],["00x0"]]}' \
  | "$cli" call "$db" graph.execute --policy tested | jq '{results,outputs}'
```

| Input | Result | Appended bytes |
| --- | --- | --- |
| `"00aBff"` | `{"ok":3}` | `00 ab ff` |
| `""` | `{"ok":0}` | None |
| `"abc"` | `{"error":"odd_length"}` | None |
| `"00x0"` | `{"error":"invalid_digit"}` | None |

Length is checked first, in Unicode scalars. Only ASCII `0-9`, `A-F` and
`a-f` are accepted. The strict `hex_decode` still raises an `assertion` for
malformed text. The [2.2 example](../examples/stdlib/checked_hex.json)
uses the original [status record](rfcs/0083-checked-hex-decoding.md).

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
`http.parse` accepts one message with a caller-supplied decoded body limit.
The ceiling is 1 MiB through `std.http` 3.0 and 10 MiB in 3.1. A caller
that supplies 1 MiB still gets that limit. `http.read_request` uses the
input snapshot. In 3.x
`ok` carries a complete request with offsets into the original bytes.
`error` carries 0 for an incomplete request, −1 for an invalid limit or
a positive HTTP status for a protocol failure. `http.header` distinguishes
`not_found` from a present empty value. It rechecks the supplied request
against the bytes and returns `invalid_request` for inconsistent metadata.
To continue a duplicate search, advance `fields_at` to the next complete
field after CRLF. The final blank line ends the search. Use `http.header`,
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
`--capabilities grants.json` to the launcher. `io.read_at(offset,count,destination)`
and `io.write_at(offset,bytes)` return a Result with the transferred
byte count. They transfer at most 8192 bytes using up to
256 calls with 32-byte blocks. A short read ends the operation. A short
write fails. Live writes can remain visible after a later failure. The
graph supplies neither an executable nor a path. The default grants are
`io.read_at_checked`, `io.write_at_checked` and `time.unix_ns_checked`.
The last supplies `time.now_unix_ns`, which returns a timestamp or a clock
error. Pass `--legacy` to the example provider only for 1.x and 2.x callers.
Use `--record NEW_FILE` to capture live replies
and `--replay FILE` to reproduce them without invoking the provider.
See [external calls](rfcs/0044-external-calls.md).

## Testing and implementation

The [2.x decimal round trip](../examples/stdlib/roundtrip.json) requires
`std.string` and `std.testing`. It uses a library assertion, a boundary
test and GraphC's seeded 256-case property suite. The `testing.samples`
helper produces a deterministic wrapping integer sequence for repeatable
cases. It has no randomness or security guarantee.

See [the sources](../stdlib/), [packaging and proofs](rfcs/0050-standard-library.md),
and [integration checks](../tests/Integration/standard_library.py).

## Resource lifetimes

Inspect `graphc stdlib list std.resource`. Version 3.0 exports five pure
functions. They operate on observations supplied by the caller.

| Function | Contract |
| --- | --- |
| `can_acquire(live, limit)` | True for 0 ≤ live < limit ≤ 64. |
| `after_retain(live)` | Return the incremented count for 1 through 63, `capacity_exceeded` at 64 or `invalid_count` outside 1 through 64. |
| `after_release(live)` | Return the decremented count for 1 through 64 or `invalid_count`. Zero is a valid final count. |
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

## Encode and decode Base64 bytes

`std.encoding` 3.1 adds `base64_encode_bytes`, `base64_decode_bytes`,
and `base64_decode_bytes_checked`. Use the byte APIs for binary stdin,
network payloads and other byte buffers. They accept the standard alphabet
with canonical padding. The checked decoder takes an exclusive bytes
destination, appends the decoded bytes and leaves the destination intact on
failure. The text APIs in this release use the same codec and keep their
typed interfaces. Explicit pins to earlier releases retain their original
recipes. [RFC 0174](rfcs/0174-byte-base64.md) specifies the byte contract.
