# RFC 0061 — Package transports and launcher-supplied paths

## Decision

A service operator can pin one stream transport to the listener of a
[standalone service](0057-tcp-services.md). The supervisor owns the
transport for the entire connection. [Native graph calls](0060-native-package-bindings.md)
still have one invocation's lifetime. A handler can open a database,
bind values, commit a transaction and close its handle within one step.
The next step sees the same stream and any durable external changes.
It cannot reuse the previous step's native handle.

A TLS handshake can require multiple reads and writes before the first
application byte exists. The supervisor already owns nonblocking sockets,
deadlines, cancellation and admission. Reusing the [task scheduler](0059-service-scheduling.md)
keeps these responsibilities together. The library implements the protocol.
Application logic, request parsing and response bytes remain graph nodes.

## Package identity

A `graphc.package/3` manifest has the ordinary name, version and dependency
map, a required export module and a `transport` contract. Its eight fields
are illustrated below.

```json
{
  "abi": "graphc.transport/1",
  "library": "stream",
  "version": "1",
  "capability": "stream.accept",
  "options": ["config"],
  "effects": ["filesystem.read", "network.receive", "network.transmit"],
  "targets": ["aarch64-unknown-linux-gnu"],
  "assumptions": ["Trust the operator's stream adapter and its configuration."]
}
```

The library, version, assumptions and target rules follow RFC 0060.
`capability` and effects use GraphC capability names. The effects describe
what the supervisor may do, independently of the handler signature. The
options list declares required path labels using the ordinary identifier
syntax. Each list has 1–32 unique entries. No path, library search flag,
adapter object, grant or credential is carried in this contract. A transport
package can also export ordinary deterministic graph operations for inspecting
public metadata. Installing or calling them never activates a listener.

A `graphc.package/2` native contract can additionally declare `options`
with the same label rules. This enables an operator to choose, for example,
a durable database at launch. A transport manifest and a native manifest
are distinct. A project can depend on both.

Use `graphc.bundle/5` for transport packages and native packages with
options. Earlier feature sets keep their existing canonical bytes. Readers
rederive the appropriate bundle tag and check the whole manifest. The
existing package digest and lock capture the new contracts. Reject a
compatible update that changes either trust boundary, including target,
options and assumptions. Review that decision explicitly in a new selection.
`graph.packages` exposes the ABI, library, version and option names plus
the transport grant or native operation count. Request `verbose:true` for
the full contract. See `graph.describe` topic `native` for complete templates.

## Operator selection

Pass a local operator document to `graphc build [DB] --service --native FILE
--exe NEW_FILE`. The following schematic document shows the new fields.

```json
{
  "format": "graphc.native-links/2",
  "target": "aarch64-unknown-linux-gnu",
  "max_resources": 0,
  "bindings": {},
  "transport": {
    "package": "example.stream",
    "digest": "<installed package digest>",
    "object": "/operator/stream.o",
    "sha256": "<object SHA-256>",
    "libraries": [],
    "library_dirs": []
  }
}
```

- A non-null transport requires `--service` and an installed package
  digest. Verify its declared target and object bytes on each link.
  One transport can serve an entry with no graph external calls.
  Use `transport:null` for a command or plain TCP.
- `bindings` retains RFC 0060's exact operation and ownership checks.
  Every v2 binding and transport also requires `library_dirs` with up to
  eight absolute system directories per adapter. Only the operator can
  supply these linker search paths. Linked libraries and the dynamic loader
  remain trusted. The object hash alone cannot identify system libraries.
- Reject ambiguous option labels across loaded adapters, more than 64
  combined labels, or a transport capability that shadows a graph call.
  The transport's per-peer objects are bounded by the connection window,
  separately from `max_resources` for each graph activation.
- `graphc.native-resolution/2` records the transport, contracts, package
  pins, adapter hashes, target, library names and directories, operation
  budgets, service mode and entry. Hash the canonical receipt without its
  digest under `native-resolution/2`. Object paths and launch values are
  excluded. Existing v1 links retain their resolution domain and behavior.

## Launch and lifetime

Pass exactly one `--grant NAME` per operation and one for the transport.
Pass one `--option NAME /absolute/path` per required path. Reject missing,
duplicate, undeclared and non-absolute grants before activation. Paths are
non-root strings up to 4096 bytes. The trusted adapter retrieves a borrowed
path through [`graphc_native_option`](../../include/graphc/Runtime/NativeOptions.h).
It must validate the object kind, ownership and any provider-specific
requirements. A path is a grant to a trusted adapter. It provides no
filesystem isolation. Keep the directory, loader environment and host
account under the operator's control.

`--state -` consumes a single JSON seed from standard input through EOF,
bounded at 1 MiB, before startup. Reject embedded NUL, trailing values and
invalid state. This keeps private initial state out of arguments. The
ordinary typed validation, arena and serialized state limits still apply.
The graph can read this state. Use only a trusted program.

The supervisor validates the [`GCTransport` table](../../include/graphc/Runtime/Transport.h),
library and ABI version before configuration. Configure once, before
the listener opens. Destroy a successful configuration after closing all
its peers. The transport must be nonblocking during peer operations.

1. Accept into the bounded peer window. Open a transport on the borrowed
   descriptor. Count a negotiating connection toward admission and the
   lifetime deadline. Bound negotiation by `--handshake-ms` (1–60000 ms,
   default 5000) and the remaining whole-connection lifetime.
2. Emit `accepted` only on handshake success. Failure or timeout releases
   the slot without invoking an application handler for this peer.
3. A read, write, handshake or shutdown can request read or write readiness.
   Retry the same operation under the original absolute deadline. Keep
   the unsent buffer, address and length stable across retries. Accept only
   positive counts within the proposed span. Transfer at most 64 KiB
   per ready task per poll iteration. `pending` signals already available
   plaintext, avoiding a wait for another packet. An incomplete record
   alone must never signal pending plaintext.
4. Only an orderly end of input yields `eof`. A truncated stream yields
   `disconnected`. On a graph close, bound graceful shutdown by 250 ms and
   the remaining deadline. Cancellation can skip that wait. Release each
   successfully opened transport exactly once before retiring its socket.
5. The final event additionally reports `handshakes`, `peak_established`,
   `transport_errors` and `peer_aborts` for transport builds. Aborts count
   abrupt stream loss separately from protocol and adapter failures.
   Negotiation timeouts contribute to `timeouts`.

These rules allow a TLS adapter to implement [OpenSSL retry and EOF
semantics](https://docs.openssl.org/3.6/man3/SSL_get_error/),
[partial writes](https://docs.openssl.org/3.6/man3/SSL_write/) and
[buffered input](https://docs.openssl.org/3.6/man3/SSL_pending/).
GraphC itself has no TLS or database dependency.

## Trust, verification and invalidation

The supervisor passes plaintext and typed events into graph steps.
The supervisor and forked workers share one trust domain. A fork inherits
a copy of process memory, potentially including keys and library state.
Trusted native code can access that memory and has the executable's OS
permissions. Process isolation bounds failed steps. It cannot protect
credentials from a malicious native adapter, reverse committed external
writes or account for all native memory. Never link an unreviewed object.

No CLI or MCP process loads an adapter or executes generated graph code.
Verification uses synthetic events and exact typed recordings. The ABI
does not claim proof of protocol security, library correctness or durability.
A transport handshake is live I/O outside the graph verification model.

The language, service event layout, query keys, store schema and worker
protocol are unchanged. Object queries depend on graph semantics. Changes
to adapter bytes and search directories affect the link receipt and trigger
a fresh link, independently of graph object reuse. Launch paths, seed and
network traffic never enter a verification key. The standalone host is
regenerated at each link. Relink old executables to use the new host.

The [integration fixture](../../tests/Integration/transport.py) checks
pinning and denied grants, cached and fresh artifacts, a search-path
change, bounded state import, buffered reads, opposite-direction retries,
partial writes, timeout, cancellation and exactly-once peer cleanup.
Its [test adapter](../../tests/Integration/transport.c) uses a deliberately
unencrypted local stream so the core suite stays library-independent.
