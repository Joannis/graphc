# RFC 0010 — Deterministic property tests and bounded fuzzing

Accepted for pure scalar functions. Both suites use the existing `test` kind, subject
edge, permissions, policy gate and `run_test` query. They can provide empirical evidence
only. A property test checks a Boolean predicate against native observations. A fuzz test
checks that the bounded inputs return without triggering a runtime guard. Neither counts
as a unit or integration example or a formal proof.

## Payload

Use `subject`, `suite` (`property` or `fuzz`), signed i64 `seed` and `cases` in 1–256.
Only `property` also requires `predicate`, with exactly the grammar and types of a contract
postcondition. Unknown fields are rejected. The generator samples the whole signature
domain. It does not filter inputs according to attached contracts. Only total predicates
over the sampled cases can pass. Use a lazy `if` when the predicate itself divides.

## Generator v1

Cases and argument positions are zero-based. For the first five cases, choose the
i64 at position `(case − argument) mod 5` from `[0, 1, -1, INT64_MIN, INT64_MAX]`.
Boolean values are the low bit of the sum of the two indices. This deliberately
exercises divisors of zero and the signed overflow pair. Small campaigns can consist
entirely of these seed-independent cases.

For each remaining scalar compute the GraphC digest with domain `test-sample` over the
canonical array `[1, seed, case, argument]`. Read its first eight octets as a big-endian
unsigned word. Use that bit pattern as a signed i64 or its low bit as a Boolean.
No host randomness, time, files, service or mutable corpus participate. Repeated inputs
are allowed. This is bounded input generation without coverage feedback or shrinking.

## Evaluation and evidence

Use one worker, link and cumulative timeout per test. The parent checks predicates with
a bounded evaluator for the call-free expression subset. Its arithmetic uses unsigned
wrapping, checked signed division, strict Boolean operators and lazy conditionals.
Do not pass compiled predicate code to the compiler process.

A complete run records the generator version, seed, count, `test-inputs` digest of the
ordered input arrays and `test-outputs` digest of the ordered typed scalar results.
A guard failure stops the batch and returns its input, case index, originating node
and reason. A completed batch with a false or undefined predicate reports the first
such case and its actual value. Worker or resource failures are inconclusive and
non-reusable. Test code, generator, guard semantics and worker implementation have
versioned query identities. The seed and count belong to the test revision.

Statistics separate `test_executions` (obligation callbacks), `test_cases` (observed
invocations including a failing guard) and `jit_links`. A timeout with no complete
response can leave the number of attempted cases unknown. No cases are counted for
that response. The portable input and output digests of the
[example](../../examples/sampled.json) are checked by the cross-platform test suite.
