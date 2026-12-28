# MCP request cancellation

`graph-mcp` tracks tool requests by the JSON-RPC request identifier within one
stdio session. Protocol control messages continue on the input thread. A
cancellation notification removes matching queued calls before dispatch. The
worker marks a dequeued request as active while holding the same queue mutex,
so cancellation can reach it on either side of that transition.

For CPU row execution through `graph.execute`, the active request’s flag
reaches the isolated worker and a nested external capability provider. A
supervisor that observes cancellation reaps its child. A cancelled operation
returns no tool result. Completed calls retain their result when cancellation
arrives after completion. Committed GraphC changes and already completed
external effects remain visible.

On stdin EOF the dispatcher finishes accepted calls and joins its workers. This
allows a batch client to close stdin after submitting requests and still read its
replies. Operators can pass `--discard-on-eof` to drop calls still waiting in the
queue when stdin closes. In-flight operations may finish before the session
closes. Cancellation notifications and result encoding follow the existing MCP
protocol.

A tool caller can supply `_meta["graphc/timeoutMs"]` with an integer from
1 through 60000. The server measures that interval from admission using its
monotonic clock. For an expired queued request, the server releases the
queue slot and returns a tool error with code `timeout`. An expired queued
publication leaves its draft available for a later explicit request.

CPU row execution uses the same deadline in the isolated worker and nested
provider supervision. The response distinguishes expiry before dispatch
from expiry during execution. Already completed external effects remain
visible. A dispatched operation without cooperative deadline support can
finish and return its actual result. Callers that omit the metadata use
the launch configuration for worker and solver limits.

The queue has a shared ceiling of 256 pending calls and three dispatch
lanes with at most one active call each. A reserved admission allows an
explicitly pinned snapshot read to enter a full ordinary queue. Pinned
snapshot search/query and expression diff have their own lanes. Operations
that use the launcher's `--jobs` pool dispatch on the ordered lane, so their
in-flight verification and compilation share one launcher job ceiling.
Protocol control messages are processed outside the tool queue.
