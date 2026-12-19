# RFC 0146 — Preserve host failures at the execution boundary

The [checked standard library](0144-checked-standard-library.md) exposes
domain errors through typed GraphC outcomes. Failures of the launcher,
worker, reply channel or supervision machinery can prevent any value from
reaching a caller. The host must fail the invocation in that case. No
GraphC function, adapter or generated job runs inside the authoring process.

## Host API contracts

The standalone drivers embed private C helpers. Each fallible operation
checks the return value specified by its API. Small shared checks are
inline functions. Ownership changes happen once, including on failure.

| Host operation | Success condition | Failure policy |
|---|---|---|
| Number conversion | Parsed the full numeric token in range. A representable subnormal is permitted. | Reject the argument. A returned Boolean must also be exactly 0 or 1. |
| Formatting and output | Each character, formatted field and nested value succeeded. A final flush and stream error check succeeded. | Exit 3 on output failure. Ignore SIGPIPE in standalone drivers so a broken pipe reaches this check. |
| Diagnostic output | Formatting and flush succeeded. | Preserve an existing nonzero exit status. Failure to deliver explicitly requested task statistics prevents successful completion. |
| Snapshot input | A bounded, complete stream through EOF, with no read error. | Report an input, memory or size error. Do not retry reads that make no progress. |
| Monotonic time | Valid seconds and nanoseconds with space for the maximum deadline. | Report host failure on a clock or timer error. Only expiration is a timeout. |
| Native recording | Every write and flush succeeded, the cursor fit the budget, and the final close succeeded. | Reject capture on failure. Clean up the exclusive reservation only when its device and inode match. |
| Task and service children | Setup, descriptor isolation, complete reply and successful exit before the deadline. | Discard incomplete work. Cancel and reap remaining children. Report failure if cleanup cannot be established. |
| Socket I/O | Readiness, progress within the offered span, or an explicit orderly EOF. | A failed send, read, shutdown or drain disconnects the peer. Exhausting the drain deadline reports timeout. |
| Lease transfer | A successful worker returned exactly one descriptor on its private channel and the receiver set close-on-exec. | Discard unexpected descriptors. A failed transfer invalidates the reply. |

Memory copies, comparisons, byte order conversions, freeing a valid
allocation and the return of a previous alarm interval have no separate
failure convention here. Bounds, lifetimes and pointer validity remain
preconditions. In a forked child a failed isolation step terminates the
child before it enters generated code. Process exit releases its remaining
private descriptors and mappings. The parent still checks the exit.

## Cleanup and publication

Register each live child before the parent's first fallible cleanup.
A completion channel closing is only a wakeup. Poll the process with
WNOHANG until it exits or the supervisor's deadline expires. Retry
interrupted waits. ECHILD ends our ownership of a pid. Never signal that
pid again. If the OS refuses termination, avoid blocking indefinitely
on a live process and fail the group or service. The host cannot promise
reclamation when the OS itself fails.

Consume a descriptor before returning its close result. Never retry
close on an uncertain descriptor number. Preserve an earlier failure
while attempting the remaining independent cleanup. A cleanup error
prevents an otherwise successful service from issuing a stopped receipt.
A transport retry must report zero progress. Resubmitting a prefix could
duplicate a write. The session, listener and worker wire contracts stay
as defined in [RFC 0057](0057-tcp-services.md),
[RFC 0061](0061-service-transports.md) and
[RFC 0081](0081-structured-task-groups.md).

Register a newly transferred native owner before the next timer check.
Emergency cleanup uses the [release failure hook](0142-fallible-release.md).
A process killed by a deadline, signal or crash can bypass cleanup.
Recording assumes an operator-controlled parent directory. No guarantee
is made about durable writes, rollback, the environment or an adapter's
internal handling of unreported errors. A failed output may have emitted
a prefix. A completed recording describes the calls even if subsequent
delivery of the program's output fails.

## Evidence and identities

The worker stamp includes the task runtime. The adapter probe stamp
includes the command, recording, formatting and failure-handler sources.
A new standalone link incorporates the embedded drivers and receives a
digest of its own bytes. Public provider layouts, worker frames, recording
formats and graph storage are unchanged.

[The integration test](../../tests/Integration/runtime_errors.py) compares
fresh and warm builds over MCP and runs linked commands with broken
pipes. Isolated C children inject malformed return words, short writes,
failed close and wait calls, clock faults after acquisition, malformed
transport progress and premature channel closure. A descriptor transfer
test checks when a real socket peer observes EOF. These are observations
of the exercised paths, independent of graph replay.
