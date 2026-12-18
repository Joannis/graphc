# RFC 0071 — Check service actions against the current event

## Decision

Ship `resource.current_action(event, action)` in `std.resource@2.1.0`.
Use it in newly scaffolded HTTP services immediately before returning
the action. The service event and action types are the existing ones
from [RFC 0057](0057-tcp-services.md). The function has a pure graph
contract over those values.

* Bind and stop carry an empty handle. Bind requires an idle start or
  closed event with no listener. Shutdown permits only stop.
* Listen uses the listener from the bound event. Accept uses the listener
  when no peer is attached and the service is listening or retiring a
  previous connection. Closing a listener requires an idle event.
* Send, receive and peer close require the current nonempty peer and
  an active event. EOF rules out another receive. An old generation or
  a different nonce fails the comparison.

Compare complete tokens. Never project generation or nonce as an
authorization decision. These supervisor tokens travel in service
frames. Native tickets use the separate
[checked resource protocol](0068-resource-lifetimes.md) and must be
consumed in a single invocation.

## Limits

The proof establishes the predicate over the provided event and action.
Only the supervisor knows whether the event is genuine, the socket is
live and the task can act on it. It still checks grants, slot ownership,
concurrent tasks, readiness, output size and timeouts. Neither tests on
synthetic events nor this predicate authorize a socket operation.

## Compatibility and validation

Retain the original `std.resource@2.0.0` recipe and bundle digest.
The service template depends on `^2.1.0`. Existing project sources,
locks and graph schemas are unchanged. During bootstrap catalog repair,
exclude recipes newer than each original selection. Continue to require
the previously approved index digest. The full catalog and independent
package workspaces remain unaffected.

The standard library acceptance suite compares historical digests and
fresh builds. The project suite restores a 2.0.0 catalog from its lock
and repairs a removed catalog without changing the source index. The
application suite checks scaffold imports, worker runs and separate
live clients.
