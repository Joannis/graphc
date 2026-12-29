# RFC 0177 — Native verification activation cost

Preserve the isolated test template of RFC 0172. Every test evidence query
that executes transfers its own fixture, enters generated code in a newly
forked or single-use child, validates the reply and requires that child's
successful exit. The template retains only the linked code. Policy, evidence
identities, wall deadlines and process limits remain in their normal paths.

A writing worker needs the full 16 MiB output address range, regardless of
the fixture length. Use a zero-initializing allocator for that fresh range
before entering the syscall filter. The platform allocator can reserve
demand-zero pages and populate them when first accessed. Reservation failure
is recoverable. A result still publishes only the checked number of
initialized bytes, and a failed guard still publishes no captured output.
The allocation belongs to the execution child and is destroyed on exit. No
backing store or other worker shares its bytes.

Keep the template activation PID reserved until the supervisor acknowledges
that it finished the socket and footprint checks. Reap the child with an
exit notification after that acknowledgement, with signal delivery coordinated
with the nonblocking wait to avoid missing an exit or a cancellation. A
nonzero or signalled exit fails the test. The supervisor still owns the
absolute deadline and process group cleanup.

Count worker request transfer, startup, link, pre-activation setup, response
and reaping separately, with result validation in the verifier. Setup includes
standalone linking after transfer when applicable. Observed response time
includes generated-code execution, reply transfer and notification until EOF.
These are sums across activations and can overlap across verification jobs.
A cached evidence result increments reuse without contributing to these stage
timings.
Fixtures, output, and generated-code execution remain private to a single
activation. The worker and test stamps change through the existing source
fingerprints. The native request and result formats retain their versions.
