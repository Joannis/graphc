# RFC 0176 — Base64 dispatch and native output staging

The standard byte codec selects SSSE3 at runtime on supported x86-64 hosts.
The ordinary compiler target requires only the baseline ISA. A portable
lookup handles unsupported hosts, explicit scalar tests, wide text scalars
and short tails. AArch64 continues to use its existing NEON specialization.

The size scan may skip a vector only when every byte is a valid digit. On
any invalid vector it resumes at the first byte of that vector. Length,
first invalid digit or misplaced padding, and canonical unused bits keep
the RFC 0174 order. The scan finishes before any destination reservation.
The decoder reads only complete digit groups in its vector path and writes
each group within the exact destination extent.

## Standalone host output

A framed CLI can defer copying one nonempty contiguous byte or ASCII range
into its staging sink. It checks the entire range against the remaining
output budget first. The ordinary output cursor advances exactly as it
would on a copy. Later inline writes can only append after the recorded
range. Other bulk writes and arena mutations materialize the range into
the sink before any conflicting access. A release can keep the range
staged if it only retires a descriptor and shrinks the used extent. Arena
allocation materializes it before reusing bytes or a descriptor slot.
Compaction materializes it before moving any payload. A guard failure
publishes no staged span. On success the standalone host publishes the
sink prefix, deferred range and sink suffix in order.

This optimization requires a host that owns stable input, arena and sink
buffers through publication and accepts a deferred span at the output
boundary. Ordinary arena callers, workers and capability transfers
continue to receive the fully materialized sink. Capture of a deferred
span does not extend the graph lifetime of a descriptor or change arena
accounting. The generated host keeps the deferred state outside the arena ABI and frame.
The framed CLI reads its immutable input snapshot into one bounded
allocation. The arena and output limits remain independent of process RSS.

The existing codec and emit semantics apply to all package pins and transfer
formats. Native host source and worker source stamps invalidate earlier
compiled implementations. The trusted host implements the optimization.
Observations remain scoped to their exact runtime stamps.
