# RFC 0057 — TCP grants and persistent GraphC services

## Decision

A service is a series of ordinary bounded graph invocations. The graph
receives an event, persistent application state and an immutable input
snapshot. It chooses the next socket action and may stage bytes. Only
the separately launched native service interprets actions. There is no
unbounded expression, background thread, provider session, or socket
descriptor in a graph. Verification can replay a step without a network.

`graphc build [DB] --service --exe NEW_FILE` links the selected native
entry with the fixed [transport](../../lib/Runtime/Net.c) and
[supervisor](../../lib/Runtime/Service.c). Omit the database to select
the current [project](0054-project-discovery.md). The usual entry, view,
module, target, policy, budget and object-integrity checks apply.
Both native executable modes check the baked-in arena budget against
reachable [resolution assumptions](0055-composable-bounds.md) at
link time, just as the worker checks its launch budget. A shortfall
returns `stale_resolution`. A callee's fresh-arena bound cannot certify
that a caller's other live allocations leave enough room for the call.
`graphc run`, the CLI, MCP server and verification workers never start
a listener. There is no application-specific C code or installed
runtime helper to launch.

## Entry and lifetime

`graph.describe` with `{"topic":"service"}` provides the exact type
descriptors, effects and a starting event. `graphc.service/1` uses
the [frame ABI](0016-structural-values.md) with the following alternatives.

* `(event, S) -> {action, state:S}` for an inline state that fits the
  remaining 57 input slots and the nested output record. The state
  starts at all zero words if that is a valid value. Supply `--state JSON`
  to initialize it explicitly.
* `(event, mut<S>) -> action` for an [owned collection](0047-owned-collections.md)
  including nested storage. The launcher must supply `--state JSON`.
  Each step imports the last committed contents into a fresh bounded
  arena. It exports a checked canonical value, releases the owner and
  must leave no live arena allocations. The serialized state is limited
  to 16 MiB. Only contents survive. A handle to storage, a loan or
  reserved capacity cannot escape to the next step.

Both forms require `input` and `output`. The collection form also
requires `memory`, which is optional in the inline form. External
calls require [native bindings](0060-native-package-bindings.md)
at link time. Invoke a step in the worker with two ordinary arguments,
explicit input, a recording for external calls and, in tests, expected output.

An event has `kind`, `listener`, `peer`, `port` and `size`. The first
event is `start` with no handles, port zero and size zero. While bound,
the port is the actual local port. Size counts newly received or sent
bytes. On other events it is zero, except that a failed send can
report a transmitted prefix. Input length is the accumulated byte count.

Each handle is an opaque pair of unsigned 64-bit words. Copy the pair
from the event. The absent pair is all zero. The supervisor issues a
monotonically increasing generation and a random nonce per lifetime.
It checks both against the current socket and its role. Once retired,
a token cannot name a later socket in the same service, even on reuse
of a file descriptor. The graph can construct arbitrary pairs but
cannot thereby choose an endpoint, create a socket or authorize I/O.

## Actions and events

[`std.net`](../../stdlib/net.py) constructs records with `kind`,
`handle`, `limit` and `timeout_ms`. Set unused fields to zero or the
absent handle. Each operation has an exact record-construction contract.
The supervisor checks the complete action independently of its origin.

| Constructor | Required conditions | Next event on success |
| --- | --- | --- |
| `net.bind()` | No listener, explicit launcher grant | `bound` |
| `net.listen(listener, backlog)` | Bound, idle listener, backlog 1–1024 | `listening` |
| `net.accept(listener, ms)` | Listening and no peer | `accepted` |
| `net.receive(peer, bytes, ms)` | Live peer before EOF, 1–16,777,216 bytes | `received` or `eof` |
| `net.send(peer, ms)` | Live peer, nonempty staged output | `sent` |
| `net.close(handle)` | Live peer or idle listener | `closed` |
| `net.stop()` | No staged output | Exit |

Only `send` accepts output. A receive appends one available chunk to the
current peer's snapshot. A short read is progress. EOF keeps the input
available for a final response. A send drains all staged bytes and
clears the snapshot on success. A closed or retired peer loses its
snapshot. Both the input and the output are capped at 16 MiB. Asking
for more input when the buffer is full disconnects the peer.

`net.advance(event)` supplies the default serial lifecycle. It binds,
listens with a backlog of 64, accepts with a 30 s timeout and requests
16 KiB per receive with a 5 s timeout. Override `received` to handle a
complete message. The default closes on EOF or a successful send,
accepts again after a peer closes, times out or disconnects and stops
at shutdown.

## Authority and bounds

At launch require exactly one `--listen IPv4:PORT` or
`--listen [IPv6]:PORT`. Parse a numeric IP literal, with IPv6-only
sockets for IPv6 grants. A wildcard address authorizes every matching
local interface. Use loopback for local applications. Port zero asks
the OS to allocate a port. A fresh bind is limited to the same grant.
There is no name lookup, outbound connect or ambient grant. Hostname,
provider and filesystem authority do not follow from a listener.
The transport owns one listener and at most one accepted connection.

* Timed actions require 1–60,000 ms. Sockets are nonblocking. Compute
  an absolute monotonic deadline once per action and preserve it across
  partial transfers, interruptions and retries.
* `--step-ms` defaults to 1,000. `--connection-ms` defaults to 10,000.
  Both accept 1–60,000. The connection deadline starts at accept and
  bounds all subsequent peer steps and I/O, including the last send.
  Each peer also has a ceiling of 4,096 steps.
* `--max-connections N` stops after the last accepted peer retires.
  The optional limit is 1–1,000,000,000. Without it the service can
  accept indefinitely.
* Standard output carries a flushed JSON line with `event` equal to
  `listening`, `host` and `port` after listen succeeds. Normal exit
  reports `stopped` with the number of accepted `connections`.
  Diagnostics are JSON lines on standard error. Invalid launch options
  exit with status 1. Fatal runtime failures use status 3.

For each step the supervisor forks a child that closes both sockets
before invoking the graph. The child has private input and arena pages
and a bounded shared reply. The parent waits on a pipe, kills overdue
children, reaps every child and checks exit, completion, result shape,
output size and action before committing state. Guard failures, timeouts
and invalid actions discard the tentative state and all staged output.
A failed peer step retires the peer. A failed control step is fatal.
Failed reads or writes report `disconnected`. A deadline reports `timeout`.
An accept timeout leaves the listener available.

A successful step commits state **before** dispatching I/O. Count a
completed send on `sent`. A later socket failure can leave a visible
prefix. Never replay it on a new connection. `sent` means the local
socket accepted the bytes. It gives no application acknowledgement.
When the next action closes that peer, shut down the write side first.
Drain up to 16 MiB of remaining input for at most 250 ms, subject to
the original deadline and cancellation. This lets a client finish
an upload and receive an early error response before teardown.

`SIGINT` or `SIGTERM` cancels pending accept and receive operations.
Allow the bounded current step and any final send to drain within their
deadlines. Retire sockets and issue one `shutdown` event requiring
`stop`. A second signal requests immediate termination. A direct
`net.stop()` releases resources without another event. State lasts
only for the process lifetime.

## Trust, evidence and compatibility

As with a [native application](0014-native-applications.md), launch a
trusted build. Fork separates step failure from the supervisor and
bounds computation. It does not provide the worker's Linux syscall
filter or isolate arbitrary native machine code. The host, compiler,
checked object set, operating system and launcher remain trusted.

The package records establish properties of graph functions. They do
not certify a network trace, scheduling, availability, HTTP conformance
or the live application's end-to-end behavior. Never cache an I/O result
as verification evidence. Step tests use the ordinary input, state,
output and object dependencies. The build reports the object-set digest
separately from the linked executable digest and the service format.
The driver is linked anew, with no link-result cache. Graph semantics,
IR, object and worker ABIs, query formats and store schema are unchanged.

New projects add `std.net` and [`std.http`](0058-http.md) as direct
2.x dependencies. Preserve the previous eight-package bootstrap manifest,
catalog and lock when reopening or restoring an older project. Changing
that selection requires an explicit dependency edit.

See the [service acceptance tests](../../tests/Integration/service.py)
for isolation, deadlines, cancellation, rollback, stale handles,
persistent collections and live TCP behavior.
