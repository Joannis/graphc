# RFC 0066 — Typed launcher options

## Decision

Keep authority with the operator of a separately linked command or
service. A graph may request a typed operation, but cannot select a
process variable, a DNS name, an address, a port or a file. An
environment lookup may need one approved name. A TCP provider needs
a numeric address and port independent of any DNS results. Neither
needs a configuration file or an implicit capability to read one.

Extend the [native contract](0060-native-package-bindings.md) with
typed options. Preserve the existing pointer and buffer ABIs. The
operator passes one `--option NAME VALUE` for every option of every
linked adapter, in addition to the required `--grant OPERATION` flags.
Do not infer grants, values or defaults from project source. Validate
the full option set before invoking a provider. The operator and all
linked objects share a trust domain.

```json
{
  "options": [
    "database",
    {"name":"setting","kind":"environment"},
    {"name":"peer","kind":"address"},
    {"name":"service","kind":"port"}
  ]
}
```

| Declaration | Accepted launch value |
| --- | --- |
| String label | Existing absolute path rule, 2 through 4,096 bytes starting with `/` |
| `environment` | 1 through 255 ASCII letters, digits or underscores, first character cannot be a digit |
| `hostname` | ASCII DNS labels containing letters, digits and interior hyphens, 1 through 63 bytes each, total at most 253 before an optional final dot |
| `address` | IPv4 or IPv6 literal accepted by `inet_pton` without a zone, brackets or port |
| `port` | Decimal 1 through 65535 without leading zeroes |

Each object must contain exactly `name` and `kind`. Check option names
as GraphC labels and enforce uniqueness across all linked providers.
Allow 1 through 32 declarations per contract and at most 64 total.
Transports retain their path-only format. Reject undeclared, missing,
duplicated and malformed arguments. Keep values out of the graph,
review, generated source, receipt and diagnostics. Adapters retrieve
the validated host-owned strings through `graphc_native_option`.

## Identities and trust

Use `graphc.package/4` and `graphc.bundle/6` exactly when a native
contract includes a typed object. Reject ambiguous encodings. Retain
`graphc.package/2` for ordinary native packages and `graphc.package/3`
for transports. Old package bytes and resolution domains remain valid.
The `graphc.native-links/2` envelope continues to select artifacts or
a direct ABI contract. A linked plan containing typed options produces
`graphc.native-resolution/3` with the `native-resolution/3` hash domain.
The linked receipt covers option kinds via the full selected contracts.
A change to the declaration changes the release and the native receipt.
No new query, graph store, worker protocol or replay format is needed.
Options do not change the compiled semantics of graph expressions.

Scope the backing system and network packages separately. A file
grant covers a final path in a trusted directory. A process grant
authorizes the reviewed executable and all of its OS authority. A
resolver grant can access system name services. TCP needs an independent
endpoint grant. Checking the syntax of an argument cannot make an
untrusted executable, filesystem, provider or endpoint safe.

## Evidence

Use deterministic [recordings](0063-bounded-native-transfers.md)
for graph tests. Test grant denial, live I/O, resource cleanup and
record/replay agreement in separate linked processes. Replays can
include arbitrary application data including environment values, file
contents and random bytes. Restrict capture to non-sensitive fixtures.
Replays establish the graph's behavior for those responses. They do
not establish clock accuracy, randomness, OS behavior, network identity,
external program behavior or absence of side effects.
