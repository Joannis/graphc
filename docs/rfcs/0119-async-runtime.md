# RFC 0119 — Asynchronous task trees

## Declaration and isolation

A protected `graphc.async/1` environment identifies one to sixteen distinct
handler IDs in order, the first being the root. The declaration requires
`workers` (1–8), `tasks` (workers through 64, cumulative), `mailbox` (1–32),
`steps` (1–4096 total invocations) and `deadline_ms` (1–60000). Each handler
has an interface dependency. Validation uses the exact signature returned
by `graph.describe` with topic `async`. A pure transition consumes
`({kind, peer, value}, state)` and returns
`{action: {kind, peer, timeout_ms, value}, state}`. State and messages
share one inline type of at most 30 slots and 4096 encoded bytes per value.
No task groups, capabilities, arena references or host effects cross this
boundary. This leaves the fork/join language operation unchanged.

Activate a committed snapshot under the launcher's verification policy.
Prepare a bounded, immutable map of the callable closure, with checked
object pins under reproduction policy. The `async/program/1` binding covers
the declaration revision, object map, target, policy and worker identity.
Scheduler threads never access a graph connection or a user function
pointer. Each transition runs in a supervised native child using the
existing worker protocol. Cancellation interrupts the supervisor's wait,
kills and reaps unfinished children and discards late results. No result or
schedule is cached. Existing worker and library query dependency stamps
track the implementation changes. The new environment requires GraphC
semantics 19. There is no new native ABI.

## Transitions

Task tickets are positive, start at 1 and never repeat. Each task has
one active transition at most. A transition updates private state before
suspending on its action. The next event carries that state as its value
unless the event delivers a message or a child result.

| Action | Meaning and following events |
| --- | --- |
| `spawn` | Select a zero-based handler with peer and pass value as initial state. Its `start` names the parent (0 for the root). The parent gets `spawned` with the ticket or `full`. |
| `send` | Enqueue for a task. Return `sent`, `closed` or `full`. A positive timeout waits for room. |
| `receive` | Take the earliest matching `message`. Peer −1 matches anyone, 0 the host, positive values a specific task. A drained, dead sender gives `closed`. |
| `join` | Consume a direct child's result once as `joined`, or get `cancelled` or `closed`. Zero selects any child. |
| `cancel` | Stop a live direct child and descendants. Resume with `cancelled` after cleanup, or `closed` for an invalid target. |
| `sleep`, `yield` | Resume with `timer` after the delay or `yielded` on a new turn. |
| `emit` | Wait for space on the bounded host output queue, publish the value with its sender ticket and resume with `emitted`. |
| `done` | Return the value and stop unjoined descendants. The root result ends the run. |

Only receive, join, send and emit admit an optional positive timeout
(`timeout` event), in addition to the delay for sleep. Use zero for unused
fields. A failed worker, invalid action, exhausted step budget or global
deadline stops the tree. A terminal observation waits for all active
invocations to exit. Prior emissions remain observable. Scheduling, timers
and interleaving across senders are nondeterministic. A checked transition
is no liveness proof. The runtime trusts host process isolation and clocks.

## Session protocol

`graph.async_start` takes the environment ID and state. A session reserves
up to eight workers in total until runs are closed. Use the returned
instance and sequence for every mutation. `graph.async_send` accepts one
event into the root mailbox or returns `accepted: false` without advancing
the sequence. `graph.async_poll` waits up to 10000 ms and removes at most
100 events, advancing once even on an empty page. `graph.async_status`
reads counters without consuming events. `graph.async_close` cancels,
joins, drains and forgets the run. The same cleanup runs on disconnect.
Handles and queues are ephemeral. A lost poll response cannot be replayed.

`graphc async DB --root UUID --state JSON` emits JSON lines through
completion. With `--interactive`, send one JSON object per line using
`send`, `poll` (milliseconds), `status` or `cancel`. EOF cancels outstanding
work. The [integration test](../../tests/Integration/async_runtime.py)
exercises actual worker isolation, queue limits, signal handling, snapshot
pins, policy and timeouts. [Scheduler tests](../../tests/Unit/AsyncTest.cpp)
force cancellation with an executing child and validate malformed replies.
