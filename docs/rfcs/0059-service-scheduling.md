# RFC 0059 — Bounded asynchronous service tasks

## Decision

Keep the deterministic event handler and socket grant of [RFC 0057](0057-tcp-services.md).
Add a [scheduler](../../lib/Runtime/Scheduler.c) to the linked executable. The
launcher chooses how many clients can be active and whether state is shared.
The [HTTP example](../../examples/web_server.py) needs no graph change to
handle overlapping connections.

```sh
./server --listen 127.0.0.1:8080 --concurrency 256 --buffer-bytes 33554432
./server --listen 127.0.0.1:8080 --concurrency 1000 --state-scope peer --workers 4
```

| Launch option | Default | Range and meaning |
| --- | --- | --- |
| `--concurrency` | 1 | 1–4096 simultaneous peer tasks |
| `--state-scope` | `shared` | `shared` or `peer` |
| `--workers` | 1 | 1–16 concurrent graph steps, at most the concurrency limit |
| `--peer-bytes` | 16777216 | 1–16777216 per input snapshot or pending send |
| `--buffer-bytes` | 67108864 | 1–1073741824 across retained payloads |
| `--shutdown-ms` | 5000 | 1–60000 for draining accepted work on a signal |

The connection count limit (`--max-connections`) still applies over the
entire run. Allow room in the descriptor limit for the peers, workers,
standard streams, listener and a temporary pipe. The host checks a minimum
of `concurrency + workers + 5` before startup. The launcher is responsible
for any additional inherited descriptors and host resource limits.

## Scheduling and synchronization

The listener controller runs `start`, `bound` and `listening`. Its first
`accept` arms a window of up to `concurrency` peer tasks. The parent
accepts up to 32 at a time. At capacity it removes the listener from
polling and suspends the accept timer. Backpressure then reaches the
kernel backlog. With room, a successful accept resets the timer. An
accept timeout delivers `timeout` to the controller. A terminal peer's
`accept` frees its slot and renews admission, without extending an
already running accept deadline or overriding a pending controller step.
Only the controller or the last retired peer can close an idle listener.
`stop` explicitly stops the whole service, including from a handler.

Each accepted connection has its own sequential event stream. It owns
one slot through its terminal event. A peer can only receive, send or
close with the exact current handle in **its** slot. Even a token from a
still live sibling is invalid. No graph operation names another task.
Each peer can have one queued event, running step, pending receive,
pending send or bounded close drain. Poll each ready socket for at most
one 64 KiB transfer per round. Preserve offsets and absolute deadlines
on partial transfers. Select ready slots round-robin. The parent can
progress other I/O while a child computes or a client stalls.

* With `shared` state the parent serializes steps, including the controller,
  through one worker slot. Each step reads the last committed version.
  The validation and commit form a single critical section. No version
  conflicts, speculative reruns or lost read-modify-write updates occur.
  Multiple workers with shared state are rejected. Two steps separated
  by I/O can observe intervening updates from other clients.
* With `peer` state the controller and every connection start separately
  from the launch seed. Updates persist only within that task. Use this
  mode for parallel handler steps. A new task never inherits changes made
  by the controller, another task or the previous owner of its slot.
  For example, the HTTP example's `/count` is process-wide only in
  shared mode.

The scheduler forks a fresh isolated child per step. A worker slot holds
one bounded reply map and completion pipe during execution. Before the
graph runs, close the listener and every peer descriptor, unmap sibling
reply regions and close sibling completion descriptors. Reap the child
before consuming the reply or recycling its slot. Only the parent
publishes state, commands and bytes. Collection state crosses steps as
checked packed data. Import into a new arena and release all owners on
success. No live pointer, loan or arena ticket becomes task state.

## Bounds and failure

Charge retained input bytes, unsent response buffers and committed packed
states against the aggregate byte limit. A send replaces its input snapshot.
Check the projected total and allocate all replacement buffers before
publishing state. Failed admission of a response discards the tentative
update and output. If a peer cannot grow its input or retain its results,
retire its socket and report `disconnected`. A committed receive request
can still fail during I/O. Failed controller steps are fatal. A failed
terminal step releases the slot without issuing another terminal event.

The retained byte budget excludes fixed task structures, allocator overhead,
kernel buffers, transient copies during replacement, the immutable launch
seed and scratch space. Provision each concurrent worker for the compiled
arena, a 16 MiB output map and up to 16 MiB of exported state for a collection
handler. The service does not enforce a total resident memory limit. Use OS
limits for process resources. Keep diagnostic and lifecycle streams drained.

A task's connection deadline includes queued time. Per-action deadlines and
the step ceiling of RFC 0057 still apply. On a first interrupt or termination
signal, stop admitting peers, cancel idle waits and drain running steps,
already received requests and staged sends within the shorter of their
own deadlines and the shutdown grace period. Then kill and reap remaining
children, release peer state and issue one bounded `shutdown` step on
the controller. A second signal forces immediate cleanup. A graph `stop`
also cancels outstanding work. Cancellation cannot recall a sent prefix
or any external effect. No operation is retried on another task.

## Compatibility and evidence

The event and action layouts remain `graphc.service/1`. The stopped event
also reports `peak_peers` (simultaneously open accepted sockets),
`peak_workers`, `peak_buffer_bytes`, peer `timeouts` and buffer `overloads`.
The launch options affect live scheduling only. There is no graph, worker,
object, storage or query format change. Relink an existing executable to
pick up the new supervisor. Graph step verification reuses ordinary evidence
for explicit events, state, inputs and recorded external interactions.
Arrival order, availability and whole-service behavior remain empirical.

The [acceptance suite](../../tests/Integration/service.py) covers contention,
ownership, saturation, rollback, slow readers, cancellation and repeated
slot use. [The load driver](../../examples/service_load.py) opens 1,000
loopback clients before sending distinct requests. It checks every response,
the server-observed peak, error counters and normal shutdown.
