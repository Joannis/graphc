# 0180 — CPU selection and equivalent alternatives

Keep one graph operation and one observable contract. Select trusted native
implementations on the executing CPU, with bounded loads and exact stores.
AVX2 and AVX-512 BW/VBMI process complete blocks. Keep existing NEON,
SSSE3 and scalar paths. Validate batches before allocation and replay a
failed batch in scalar order. Never expose speculative writes on failure.
Test against independent vectors and forced lower tiers. Native variants
are part of the trusted runtime and have no solver proof.

For graph functions, allow automatic candidate discovery in profiling.
Only reusable equivalence proofs admit alternatives to timed measurement.
Keep the existing environment binding, gain policy and rollback mechanism.
Discovery must be bounded and deterministic. Explicit lists take precedence.

## Selection and safety

On graph.tune with measured windows (including windows derived from tests),
inspect the first 512 snapshot nodes in UUID order and consider up to four
other pure, non-collection functions of identical signature. Skip task
groups and the subject's own tuning entry. Set measure.discover to false
or supply measure.candidates (including an empty list) to bypass search.
graph.profile enables this search only with request.discover set to true.
Profile replay does no discovery. An equivalent function can still lose
on cost. The agent reviews the proposed changes before applying them.

A standalone host with immutable input and no outstanding deferred span
can use spare, private arena bytes as scratch for VBMI decode. Validate
each complete block before writing it and keep the last quantum for the
canonical scalar checks. No ticket, output, or allocation is published
until all checks succeed. This exception to the separate passes applies
only to non-append input views where every malformed input raises the
same assertion. All other paths retain validation before reservation.

Run tests/Integration/base64_runtime.py with --cc cc and again with
--sanitize. Run tuning.py and runtime_profiles.py with --bin pointing
to the build. Compile benchmarks/base64_kernels.c as described in its
header. Define GRAPHC_BASE64_NO_AVX512, GRAPHC_BASE64_NO_AVX2 or
GRAPHC_BASE64_FORCE_SCALAR to measure lower tiers on capable machines.
