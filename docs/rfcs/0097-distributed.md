# RFC 0097 — Retry, ordering and replica consistency

## Decision

`graph.verify_distributed` checks an executable, typed receiver against a
separate sequential reference for a finite client workload. It explores the
transport explicitly. A workload index is the external operation identity.
A handler sees exactly the supplied message value, including any application
request ID, and its own state. The checker never supplies an implicit
deduplication key. Different operations can have identical payloads.

A receiver takes `(Message, State)` and returns either the updated state
(implicit acceptance), `{accepted: bool, state: State}`, or
`{accepted: bool, reply: R, state: State}`. An optional observer maps the
concrete state to its logical value, otherwise identity is used. A reference
`(Message, Logical)` returns the next logical state or, when replies are
present, `{reply: R, state: Logical}`. All are ordinary pure discrete GraphC
closures. A receiver can keep private sequencing and duplicate suppression
metadata. A guard in a reachable execution is a counterexample.

## Transport model

One sender multicasts a nonempty sequence of at most eight operations to
one to three independent receivers. The initial states must have the same
observation. Issue order is fixed. Each operation is sent to every replica
before the next operation can be issued. The sender window advances past
the earliest operation acknowledged by all replicas. The default window
admits the whole workload.

Each channel tracks attempts, outstanding request copies, replies and
acknowledgment. A send or retry produces any count from one through `copies`
(default one, maximum four). The scheduler can deliver any outstanding
packet, drop it while the loss budget permits, or model a timeout by
retrying an unacknowledged operation, even with packets still in flight.
`attempts` includes the first send and defaults to two with a maximum of
four. `max_losses` is a shared budget from zero (default) to eight.
`loss` chooses `request`, `reply` or `both` (default). The first acknowledged
reply retires remaining identical replies on that channel. Delayed requests
remain deliverable and checked after acknowledgment.

Sends consume the finite attempt budget. Each request can generate at most
one reply and each packet is eventually consumed. Thus all maximal schedules
are finite. A terminal schedule with any unacknowledged operation fails
`require_delivery` (true by default). With it disabled the report counts
exhausted terminal states separately. If no fully acknowledged run exists,
the safety-only query returns `inconsistent`. This model assumes finite
delivery or loss, reliable local state and no forged packets. It does not
prove progress under an indefinite partition or arbitrary real-time bounds.

## Safety and evidence

At each receiver, a first acceptance must match exactly one reference
step. Rejection produces no reply and must preserve the observation.
Every later acceptance of that operation must preserve the observation
and return the original reply, even after reply loss. Accepted replies must
also agree across participating replicas.

* `ordered` (default) requires first acceptances in workload order.
* `unordered` allows any first-acceptance order at each receiver.
* `convergent` additionally checks equal observations for each identical
  set of applied operations across all replicas and schedules. A failure
  includes two paths for the same set. This is stronger than comparing
  just the final value after draining the network.

Breadth-first search keys include concrete states, application masks, the
entire channel state including original replies and the spent loss budget.
The logical observation is a deterministic function of the concrete state.
Counters describe distinct visited vertices and explored edges, never an
estimated number of successful requests. `max_states` defaults to 4,096
and is limited to 8,192. `max_transitions` defaults to its maximum of
65,536. An incomplete exploration is non-reusable `unknown` unless a
concrete violation has already been found. `proven` covers the supplied
workload, observation and transport parameters only.

`graphc.distributed/1` binds the handler, observer, specification and
network parameters. The request belongs to the query key, with closure
dependencies and reusable `finite_step` evaluations as in
[RFC 0096](0096-crash-consistency.md). Traces identify each operation,
replica and event. Replay `deliver` events against the receiver in order.
A reply loss is distinct from a request loss. A timeout does not imply
that the request had no effect.
