# RFC 0172 — Isolated native test templates

Verification keeps one evidence query per attached test. Before an eligible
execution the usual query records the transitive sources and compiles or loads
each ordered object. A local template key binds the ordered object bytes, the
entry ABI, the worker build and the launch configuration. Neither observations
nor fixture bytes are shared through this key. An engine retains at most eight
idle or busy templates in memory, each with at most 8 MiB of object inputs and
128 activations. An unavailable slot uses the single-use worker. Subjects with only one attached test use the single-use worker directly.
The template is never persisted and dies with the engine.

The standalone template links once and never enters generated code. It starts
one child per request with a private socket. Only that child receives fixture
bytes and executes the original worker logic. The child installs the ordinary
syscall restrictions and keeps its existing per-case arena, process limits,
wall deadline and failure attribution. The template waits for each child and
reports its exit status separately from the result. It retains no test data,
output, mutable arena, replay state or handles from an activation. The supervisor
uses the separately announced child PID for the existing macOS footprint check.
Timeout, cancellation, bad transport or a crash retire the template and clean up
its process group. Tests with external capabilities, replay or nested task
groups use the existing single-use worker. When a socket closes during input,
only a completely drained socket and a reaped child with no activation receipt
can use the ordinary worker. Activation receipts precede generated code. A
signalled child still reports its failure. Other native execution, verification
queries, mutation rules and request coalescing retain their existing paths.

An optional worker dialogue uses versioned startup and descriptor handoff. The
ordinary native request and reply remain compatible in shape. Worker and test
recipe stamps cover the additional dialogue. Fresh queries still execute every
selected test under the same runtime rules. Test reuse continues to be reported
only by the evidence cache. Links count completed JIT link steps and successful
template creation is counted once. Report link, worker startup, fixture transfer
and test query work separately, without treating summed parallel timings as
wall latency. Startup includes the initial template spawn when needed, while the
worker process count tracks only test activations. A test reaching execution
emits a separate receipt.
