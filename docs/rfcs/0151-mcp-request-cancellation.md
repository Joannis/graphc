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

On stdin EOF the dispatcher stops taking queued calls and joins its workers.
An in-flight operation may finish before the session closes. Other operations,
including already dispatched publications and operations without a cancellable
supervisor, retain their existing completion behavior. This change uses the
existing MCP cancellation notification and result encoding.
