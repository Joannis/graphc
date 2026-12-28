# RFC 0156 — MCP Tasks for GraphC stdio

GraphC advertises the 2026-07-28 [MCP Tasks extension][specification] when it
serves `graph.execute` or `graph.verify`. A client declares the extension in
each eligible request. The server may put the work in its existing ordered
queue and immediately return the task handle. Requests with a request deadline,
nonnegotiated clients, and earlier protocol versions receive ordinary results.

The stdio process accepts `tasks/get`, `tasks/cancel`, and `tasks/update` for
its own handles. Task IDs and wire request IDs occupy separate namespaces.
The task stores the same structured result the tool otherwise returns. A tool
result carrying `isError` is complete, while a JSON-RPC execution error is a
failed task. GraphC does not emit input requests. Updates on a known handle
acknowledge the supplied response map. Cancellation removes queued work or
signals the active worker through the existing cancellation path. Already
completed effects are retained.

A connection keeps at most 24 handles. Pending and running calls keep their
handles so they can be polled or cancelled. Terminal results remain available
for five minutes after settlement. When the registry is full the server can
service eligible calls synchronously through the same scheduler.
The registry belongs to the stdio process. EOF follows the existing queued-work and worker
shutdown policy and a new process will reject old handles. Cross-process task
resumption and unsolicited status notifications are outside this stdio scope.

`tests/Integration/mcp_tasks_wire.py` uses real newline-framed stdio requests
and a held synthetic local provider. Its positive and negative checks cover
negotiation, bounded admission, results, errors, polling and cancellation.

[specification]: https://tasks.extensions.modelcontextprotocol.io/specification/2026-07-28/tasks
