# RFC 0122 — Hot reload on a retained event listener

## Operator boundary

Run `graphc live DB --root UUID --live-store state.db --checkpoint app
--listen 127.0.0.1:0`. Supply a newline-delimited initial state on stdin,
use `--state` or replace the entry and checkpoint flags with
`--resume app`. The process binds only the numeric IPv4 loopback endpoint
granted by the operator. Port zero requests an ephemeral port. The
`graphc.live-listener/1` readiness line on stdout includes the selected
address, active generation, state and limits. Begin sending events after
readiness. No graph, MCP request or returned action grants a listener.

The protocol is for trusted local clients. Any process able to connect
can submit events and repeat known requests. A request ID is a deduplication
key, never an identity credential. Use an authenticated application transport
for other trust boundaries. The native TCP service scheduler and pinned TLS
adapters remain separate. This protocol supplies a transport for RFC 0090
reducers. It never transfers live native resources or loads generated code
in the CLI.

## Data and control

Each persistent connection carries UTF-8 JSON lines. Send
`{"event":5,"request_id":"r1"}`, optionally with byte `input`.
Request IDs are required on durable hosts and omitted on ephemeral ones.
A successful response contains `ok`, `action`, `sequence`, `generation`
and optional output. Durable responses identify the request and whether
it was replayed. A retry reports the **original** transition counters.
Use the same event, input and ID with `offset` to read another page of a
committed output. Paging cannot issue a new event. Peers cannot control
the session or access private state, handles, other output digests,
worker diagnostics or graph metadata. The graph controls its own public
actions and bytes. An error carries `ok: false` and an error code.

Only stdin can request status, pause, preview, migration, rollback or
explicit reload. To quiesce at an event boundary send `{"pause":true}`.
New requests receive `paused` until `{"pause":false}`. Preview and
activate using RFC 0090, including `if_review`. A previous commit can
be selected explicitly under the same checks. This restores code on
current state, with a migration where necessary. SIGHUP schedules a reload
of the current branch. Optional `--follow` checks the branch before
new events. Failed activation leaves prior state intact. With follow
enabled, a rejected candidate can continue to block new events until
corrected. EOF detaches stdin. Keep the operator's output stream drained.

## Scheduling and failure

Use a nonblocking, round-robin socket loop with one outstanding reply
per peer and one serialized supervisor callback across all peers and
operator actions. The loop continues to admit connections, assemble
frames and drain writes while verification or worker execution is in
progress. A partial frame has no generation assignment. Each complete
event sees one immutable generation. A slot cannot be recycled while
its transition is in flight. RFC 0121 commits the response and state
before delivery. A disconnect after dispatch may still commit. Recover
a lost response by repeating the same request on a durable host.

Bound peers by `--clients` (1–64, default 16), frame bytes by 65536,
reply bytes by 1 MiB and read/queue and write intervals separately by
`--io-ms` (1–60000, default 10000). Partial reads and writes never
extend their deadlines. The active transition has its own verification,
SQLite and worker time limits. SIGINT, SIGTERM or `{"drain":true}`
releases admission, retires incomplete requests and drains the current
reply or one assembled request per slot. After `--drain-ms` (1–60000,
default 5000) retire remaining sockets. Always finish and join an active
callback before disposing of the session. The drain budget bounds peer
I/O, not total process exit time. The final operator record reports
`drained` with counters for execution, replay, failures and timeouts.

The [integration test](../../tests/Integration/live_listener.py)
keeps clients connected through migration, rejected reload, rollback and
signal-based promotion. It also checks concurrent increments, restart,
incomplete frames, oversized input, output paging, disconnect and shutdown
while another process holds the journal write lock.
