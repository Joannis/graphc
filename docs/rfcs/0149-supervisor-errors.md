# RFC 0149 — Require complete host I/O and process supervision

Extend [the execution boundary](0146-runtime-errors.md) through the
supervisor, linker and CLI. A checked GraphC result describes what a
function returned. Successful delivery also requires complete I/O, child
completion and cleanup by the facilities that own those operations.

## Host process contracts

The private inline helpers in
[HostProcess.h](../../lib/Runtime/HostProcess.h) return zero or the
operation's error number. Callers check that result on every success path.
Destructors perform fallback cleanup after a failure.

* Register a child immediately after spawn. Check both file action and
  attribute teardown even if the first fails. Consume every descriptor
  before close. A failed close, including EINTR, leaves the descriptor
  number unsafe to reuse for another close.
* Transfer all requested bytes with positive progress. Retry interrupted
  and transient operations under the original deadline. A length-delimited
  child can finish and close before the supervisor half-closes its request.
  Darwin can report ENOTCONN with the entire reply still queued. Accept
  this only after all request bytes were sent and a poll confirms POLLHUP
  without POLLERR or POLLNVAL. Continue to require a complete reply, EOF,
  successful child exit and final close. Any other shutdown error fails
  the invocation.
* The [Metal worker](../../tools/graph-runner/main.cpp) reads one request
  through the supervisor's half-close. Enforce the 1 MiB header limit
  both before sending and while reading. Check the format and worker pin
  on every platform. On a host without Metal, reply `device_unavailable`
  only after these checks. Closing a Unix socket with unread data can
  reset the connection and discard this diagnostic. Never infer device
  availability from a failed transfer.
* For a private process group, observe exit with WNOWAIT, signal any
  remaining members while the leader's identity is pinned, then reap.
  ESRCH permits collection. Darwin can report EPERM when the only member
  is the zombie leader. In that case require a successful group inspection
  showing exactly that leader. An unconfirmed permission failure is fatal.
* Retry an interrupted wait. ECHILD ends authority to signal the child.
  On failure, give task coordinators a bounded chance to shut down before
  forced termination. If termination is refused, try a nonblocking reap.
  The host cannot guarantee reclamation when the OS refuses cleanup.
* A standalone application owns its streams and exit code. The CLI
  forwards termination requests to the still-owned child outside signal
  context. Setup, restoration and forwarding errors fail the launch.

## Publication and control

Stream output stays private through the last page, flush, error check,
file length check and close of the writer. Keep a duplicate descriptor for
read-only access through the result. A failed read of the completed spool
fails that request. The last reader releases its reference without writing
data. There is no durability claim for the temporary file.

The CLI checks complete writes and flushes for raw output, replies and
diagnostics. Failure to deliver an existing failure still yields a nonzero
exit. A control stream read error must never be treated as clean EOF, even
after a parseable prefix. The live listener accepts operator detachment
only at a frame boundary. I/O failure terminates the affected control loop.
Peer disconnects still retire individual client sockets.

The deployment directory sync retries EINTR and requires successful close.
A failed receipt, sync or output can follow a committed effect or partial
delivery. Recover through the operation's own inspection and replay rules.

## Compatibility and evidence

Worker frames, ABI, graph storage and ordinary CLI success payloads are
unchanged. Test, adapter probe and WebAssembly link query stamps include
the new supervisor helper. Reusing an old receipt cannot establish current
host I/O success.

The [worker fingerprint](../../cmake/QueryVersions.cmake) covers the
accelerator client and worker. The request layout stays unchanged.
The [protocol test](../../tests/Integration/worker.py) sends a Metal
request larger than the socket send buffer on a host without Metal.
It requires a complete error reply and a distinct failure for a stale
worker pin. This checks transport and dispatch without a device launch.

[Runtime checks](../../tests/Integration/runtime_errors.py) exercise fresh
and warm applications, actual broken pipes and an
[isolated host child](../../tests/Integration/runtime_host_errors.cpp)
with injected socket, spawn, close and wait failures.
[Stream](../../tests/Integration/stream.py) and
[listener](../../tests/Integration/live_listener.py) tests cover failed
publication and interrupted control input. The evidence applies to the
exercised host paths and environments.
