# RFC 0094 — Temporal properties over executable event transitions

Status: implemented.

`graph.verify_temporal` checks a pure GraphC (Event, State) → State reducer or
the (Event, State) → {action, state} interface of [RFC 0090](0090-live.md).
The transition is the typed function itself, including its transitive callees.
The explicit engine extends the existing ground property evaluator to calls
and assertions with a depth and work budget. It operates on normalized,
discrete inline values. It executes no native code.

## Explicit reachability

Start at `initial`. Enumerate every event of a small finite type, or restrict
the model to a caller-supplied list of 1–256 distinct event values. Record
whether that list covers the whole domain. Apply a typed optional `enabled`
predicate to the event and old state. A failing guard or a reachable state
with no enabled event is a safety failure. Check `invariant` on all states
including the initial one and `transition` on each edge. State predicates
use argument zero. Transition predicates see event, state and full result.

Cache the reachable graph separately from properties and trace paging.
It depends on the closed implementation, initial state, event alphabet,
enabling relation and exploration bounds. By default explore up to 1,024
states and 16,384 event trials. The hard limits are 8,192 states, 65,536
trials, a 16 MiB graph and a finite expression budget. `depth` can cap the
breadth-first expansion. A truncated prefix can expose a genuine failure.
Absence of a failure on an open frontier is unknown.

## Progress

Check F p (`eventually`), G F p (`recurrently`) and G (p ⇒ F q)
(`response` with `when` and `then`, including immediate satisfaction).
Look for infinite paths that avoid the goal starting at the initial state,
any reachable state or a reachable trigger, respectively. A cyclic strongly
connected component in the avoiding subgraph is necessary and sufficient.
For optional generalized Büchi fairness, require an internal edge for every
label in `fair_events`. Each listed event must occur infinitely often.
A liveness query with no fair behavior is inconsistent. Fairness does not
excuse finite safety failures.

Return a replayable prefix and a nonempty repeating suffix connecting all
required edges. `repeat_from` and `trigger` are zero-based event offsets.
Use `trace_offset` with `next_offset` for long counterexamples. Liveness is
conditional on the specified event alphabet, enabled relation and fairness.
No scheduling property of the physical environment is inferred.

## Induction

With `method: "induction"`, check the concrete initial state and symbolically
check invariant preservation, transition guards and an optional transition
predicate over every valid event and invariant state. Only enabled edges need
to preserve the invariant. This mode does not claim progress or deadlock
freedom. An arbitrary violating checkpoint may be unreachable. Unless it
is the initial state, return it as an abstract unresolved obligation.
