# RFC 0121 — Durable live state and response recovery

## Authorization and storage

Extend the event boundary of RFC 0090. With no operator grant the host
remains session-local. An explicit `--live-store DB` on graph-mcp, graphc
session, call or live grants access to a **separate private journal**.
Use one file per trust boundary. A client with the grant can read and
advance all named checkpoints in that file. Names and request IDs are
1–128 ASCII letters, digits or `._-:`. Neither field is a path. Opening
a graph as a journal or a journal as a graph fails.

The reusable graph storage layer opens a SQLite file with application
ID GCL1 and user version 1. It uses WAL, synchronous FULL, fullfsync where
available, foreign keys and the existing immediate transaction and
statement wrappers. For each stream keep a head and an append-only sequence
of `graphc.journal/1` records. The digest covers a canonical GraphC header
of up to 1 MiB, including stream, serial, parent digest, request ID, payload,
length and domain-separated digest of at most 16 MiB of binary attachment.
A unique index enforces one receipt per nonempty stream/request pair.
Compare the previous digest, append and advance the head in one transaction.
Two writers may both compute a private result but only one can publish.
A stale instance reports `stale` in status and must be resumed to continue.

At read time rehash the header, check stream, serial, predecessor and
index bindings and verify attachment bytes when retrieved. Recovery checks
the latest serial against the named head. Metadata pages omit attachments.
The local operator, SQLite, filesystem and durability of the underlying
device are trusted. Hashes detect inconsistent records. They provide no
authentication or protection against restoring a complete older database.
Keep file permissions, backup, free space and retention under operator
control. Do not copy a live SQLite main file without its committed WAL.
The journal retains history until the operator retires it. There are no
changes to graph schema 7, graph cache identity, snapshots or exports.

## Durable event protocol

`graph.live_start` with `checkpoint` creates a new stream. Alternatively
attach one with `graph.live_checkpoint` and the current handle, generation
and sequence. All later events require `request_id`. Each
`graphc.live-checkpoint/1` binds the selected commit and snapshot, branch,
entry, state checker, migration ID, verified code identity, generation,
sequence and portable state. A step also carries an immutable receipt with
the action, code and counters, the digest of the event and normalized input
identity, and optional output as the journal attachment. Input bytes are
not retained. A guard, failed checker, failed worker, stale writer or
storage error publishes no new state or response. A committed step can
outlive a lost transport reply.

Retry using the same ID and event, with either the original or current
counters, or call `graph.live_receipt` with the instance and request ID.
Changing the event or byte input under an existing ID is a conflict.
A match returns the recorded action, receipt and paged output. The outer
state and counters describe the current instance. `receipt_head` identifies
the original transition, which may have run under an older generation.
A receipt read has `replayed: true` and no execution statistics. Exactly
one state transition is committed per request ID. External delivery of an
action can repeat. The application must arrange its own idempotency at
any further effect boundary. Live native capabilities remain excluded.

## Recovery and reload

`graph.live_history` returns newest-first metadata pages with inclusive
`from` serials. `graph.live_resume` reads the latest checkpoint and checks
optional `if_head`. It reopens the exact graph digest, using an optional
replacement local commit ID for a restored graph. Run ordinary policy,
package and resolution validation, object preparation and the state
checker. Compare the entire code binding. A recorded migration remains
part of the binding and is never executed again on its migrated value.
If the compiler, worker, target, policy or evidence binding changed, review
the launch inputs and use `rebind: true` with the previous head. This
revalidates the same graph and state and commits a new generation.

Reload preview leaves the journal untouched. After all checks, applying
a reload atomically commits the state handoff before returning. Stopping
an instance or disconnecting does not remove its checkpoint. Live handles,
timers, descriptors, worker memory and speculative results are never
serialized.

```sh
graphc live graph.db --live-store state.db --checkpoint score --root "$ENTRY" --state 0
graphc live graph.db --live-store state.db --resume score --follow
```

Send `{"event":5,"request_id":"a1"}` or read `{"receipt":"a1"}`.
Follow mode looks up a retry before following branch changes. Explicit
rebinding uses `--rebind HEAD` with `--resume`. The [integration test](../../tests/Integration/checkpoint.py)
covers two independent processes, lost replies, termination, rollback after
a storage failure, migration recovery, policy rejection, byte corruption,
and warm and cache-disabled validation.
