# RFC 0075 — Return a scheduled result after cleanup

## Decision

An explicit [dataflow](0052-verified-dataflow.md) request to
`stdlib.compose` may set a zero-based `result_step`. The entry returns
that call's result after the schedule runs. For example, an open, read,
close sequence with `result_step: 1` returns the read value. A conditional
call contributes the selected arm. The compiler evaluates each call at
most once in the declared order. The existing limit of eight calls still
applies. Omitting the selector or choosing the final call gives the
original canonical request, wrapper and resolution identity.

Type inference unifies `output` with the selected result. The wrapper
binds each call to a lexical local and reads or moves the selected value
at return. The type checker rejects a second move. Later calls contribute
effects, call obligations and [resource bounds](0055-composable-bounds.md)
even when the entry discards their results. Wrapper contracts cover
the actual graph, including guards and every reachable precondition.

## Lifetimes and outcomes

A schedule returning an earlier result must pass the
[installed ownership check](0070-native-composition-lifetimes.md) for all
native resources, including contracts that use default owned lifetimes.
This applies to a replay selection too. An entry cannot return a handle,
read a released handle or leave a ticket open. A call requiring a pinned
[application policy](0072-application-obligations.md) still produces
`requires_application_obligations`. A selection grants no live authority.

For the new schedules, `unused_external_result` identifies each external
call with no outgoing value reference. The diagnostic is derived from
the validated schedule on proposal and on pinned replay. It helps an
agent locate discarded statuses. Passing a value to another stage alone
does not establish proper error handling. Use checked application control
flow to resolve domain failures and decide what to do if a release
fails. Normal sequencing cannot promise recovery from a trap or process
failure.

## Identity and invalidation

Use `graphc.resolution/4` and the `library/selected-result/1` entry digest
domain for an earlier result. Require canonical `request.steps` and
`request.result_step`, with the latter strictly before the final step.
Reuse the existing step, target, policy, body and contract pins. Include
the existing `bounds` pin exactly when the request or proof needs it.
Older manifest formats forbid `result_step`. Bump `library_resolution` to
revision 4. The build selection carries the result index. No graph
opcode, worker ABI, storage table or runtime grant changes.

The verifier reconstructs the wrapper and checks the entire selection
on replay. Changing the return source, a later fixture or a required
bound invalidates the affected resolution. The invalidation test
compares persistent and cache-disabled validation. Additional worker
tests cover a guarded proof, an owned string borrowed by a later call,
and native reads followed by explicit release.
