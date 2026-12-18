# RFC 0069 — Readable byte fixtures

## Decision

Protocol fixtures mix readable text, delimiters and arbitrary octets.
Support a source-only spelling in `graph.add_test` operations in
[package workspaces](0064-package-workspaces.md) and
[applications](0065-application-projects.md).

```json
{"graphc.bytes/1":["HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\n",0,255,"A"]}
```

An object with this reserved key must contain only that key and an array.
Append strings as their UTF-8 bytes and integers from 0 through 255 as
one octet each, in order. An empty array means zero bytes. Reject other
parts, including booleans. The key cannot be a GraphC record field.

Expand within test arguments, expected results, `input`, `expected_output` and replay data before
the ordinary schema and type checks. This includes nested record fields.
Never apply expansion to function bodies or metadata. Keep the existing
source document, compiled value, transfer and transcript size limits.
This feature grants no I/O and performs no interpolation or file lookup.

## Compatibility

`graphc.bytes/1` elaborates to the existing lowercase hex byte value.
Source reviews distinguish the two spellings. Graph revisions, package
digests and queries depend on the elaborated data. The wire protocols,
standalone capture format, replay digest and evidence versions are
unchanged. A direct API call still takes canonical bytes. See
`graph.describe` with topic `packages` or `graphc version` for support.

`api.application` compares a mixed Unicode and binary fixture with
its explicit hex equivalent, checking warm evidence reuse and a fresh
worker run with replay. It also exercises malformed source data.
