# RFC 0072 — Checked application obligations

## Decision

A source application opts in with `graphc.app/2` and an `obligations`
document. The application entry, imports and service transport have their
[RFC 0065](0065-application-projects.md) meanings. An existing
`graphc.app/1` project keeps its original rules, including
[native resource ownership](0068-resource-lifetimes.md). A package
operation with pinned obligations requires a checked application.

Use the existing typed function query for interprocedural analysis. Keep
domain rules in contracts so a package can describe a new protocol without
adding an opcode. There is no global registry of task types or physical units.
The application, its dependencies and its operator form a trust boundary.
A successful check establishes compatibility with the declared behavior.
It cannot establish that a provider implements a transition, sanitizes a
value, honors idempotency, cancels work or joins a thread.

## Documents

A pure application adding two byte counts can declare this entry contract.

```json
{
  "format":"graphc.app/2",
  "kind":"command",
  "entry":"$main",
  "obligations":{
    "format":"graphc.obligations/1",
    "params":[{"unit":"Bytes"},{"unit":"Bytes"}],
    "result":{"unit":"Bytes"},
    "operations":{}
  }
}
```

Each operation uses `graphc.operation/1`. Its policy can be embedded in the
`obligations` field beside interface, ownership and effects in a native
package operation. The application inherits reachable pins and may repeat
them exactly. The effective operations map must cover exactly the external
capabilities of the entry, including calls inside helpers. Direct native
bindings require the same declaration in the operator's contract at link.
Legacy explicit database links cannot run pinned policy operations.

Here is an operations map for a task with one worker and a mutable writer.

```json
{
  "job.spawn":{
    "format":"graphc.operation/1","effect":"lifecycle","timeout_ms":100,
    "start":{"kind":"Job","state":"Running","role":"task",
             "capacity":1,"overflow":"reject","exclusive":"Writer"}
  },
  "job.finish":{
    "format":"graphc.operation/1","effect":"lifecycle","timeout_ms":250,
    "use":{"kind":"Job","from":"Running","finish":"join"}
  }
}
```

This example needs a top-level deadline_ms of at least 350 for one spawn
and one join. For a native object use the native create and release modes.
An existing handle check and an application obligation must both pass.
The host owns the destructor. It must join any native thread before
freeing the context. See the [thread fixture](../../tests/Integration/task_probe.c)
and [executable acceptance cases](../../tests/Integration/obligations.py).

## Checking rules

1. **Obligations.** A start returns a fresh logical ticket, represented by
   an integer or the native handle. Copies share the same identity. A use
   takes that ticket as its first argument. A finish consumes it. Reject
   fabrication, stale uses, projection, storage in aggregates and escape
   from the entry. Helpers can receive or return tickets. Branch exits
   must agree on ticket identities and states. Scoped `using` and `lease`
   provide cleanup on checked exits.
2. **Fallible values.** Track Result values, Boolean operations marked
   must_check and fallible collection updates (try_push, try_extend,
   try_reserve and try_insert). Branch on a status or is_ok, use structured
   try or propagate the original result. Testing a tag and dropping the
   test does not handle an error. For a deliberate exception,
   `["ignore_result",expr,"reason"]` expands to a tag branch evaluating
   expr once. The source must retain a nonblank reason of at most 256 bytes.
   The reason is part of source review. It is absent from canonical code.
   The checker verifies control flow. It cannot judge recovery quality.
3. **Protocol state.** A use requires kind and from. An optional to changes
   the state. With both to and failure, a Boolean or Result outcome selects
   the state in the corresponding branch. Block further uses until that
   decision is made. A finish is unconditional on normal return. Model
   fallible commit or reset as a conditional use followed by separate
   terminal operations. Never claim an uncertain outcome as a successful
   commit.
4. **Structured tasks.** A task finishes through join or cancel_join.
   A task may declare a parent kind for an exclusive loan of its first
   ticket argument. The parent stays unavailable until completion. An
   exclusive label prevents overlapping acquisitions sharing that label.
   Native call buffers expire at callback return and cannot be retained
   by a child. Adapters must copy inputs or own their backing storage.
   There is no detached task operation. This covers contracted tasks
   within one invocation, including a service step. It does not schedule
   GraphC functions concurrently or analyze arbitrary native races.
5. **Deadlines and backpressure.** Every start has capacity 1 through 64
   and overflow reject. The queue role finishes through dequeue or discard.
   Count live tickets per kind and cap their combined count at 64. Reject
   paths exceeding capacity. This is static admission for declared slots.
   The adapter enforces physical queue capacity across invocations.
   With deadline_ms, require a timeout_ms for each operation, each positive
   and at most one hour. Sum sequential costs, take branch maxima and
   multiply bounded fold costs by the declared upper bound. These are
   reservations. They do not prove execution time. Reject unbounded
   effectful each. Cap the total external call count at 256.
6. **Information flow.** Marks on parameters and results contain an
   optional labels array of up to 16 labels. Use input_labels for the input
   stream. Propagate labels through data and branch results. Reject
   classified output, effects under classified control, unsupported mutable
   flows and labels outside the boundary allowlist. Only an explicit
   operation clears list removes labels. Native recording is disabled for
   classified boundaries. A marked result grants the caller access to that
   data. Policy authors must trust the caller and protect source fixtures.
   Timing, exceptions, native side channels and persistence outside this
   invocation are outside this analysis.
7. **Transactions and retries.** Each operation declares effect read,
   lifecycle, transactional or irreversible. Transactional operations must
   use a live transaction. A transaction finishes through commit or
   rollback. Reject irreversible operations and task starts inside a live
   transaction. Irreversible calls default to retry never. Use idempotent
   or keyed with max_attempts (1 through 256) for repeated attempts. Keyed
   requires key, a zero-based integer argument index. Reuse the same bound
   key value along every path. The limit counts all invocations of an
   operation, including independent requests. There is no automatic retry
   after a timeout. Recovery across invocations needs durable application
   state and a provider-side policy.
8. **Numeric units.** A scalar numeric mark may carry one nominal unit.
   Addition, subtraction and comparisons require equal units. Scaling by
   a dimensionless number preserves the unit. Division requires a
   dimensionless divisor. Reject unsupported casts and derived dimensions.
   An explicit contracted boundary can convert between units. All checks
   operate on existing numeric representations.

## Execution and identity

A checked native command or service child with a deadline owns its POSIX
real-time timer and SIGALRM handler. Arm it at native startup. Shorten it
for each call, then restore the remaining time against the original
monotonic deadline. Expiry exits the isolated process with status 124.
Forced termination may skip cleanup. Existing service supervision drops
uncommitted state and descriptors. External side effects may have occurred.
Trusted adapters must leave the timer and signal disposition intact.
Worker runs cap their existing timeout by the declared deadline. Replay
does not measure provider time.

The review digest already covers the source documents and package lock.
Report the merged policy digest in the obligations/1 domain. The checked
link records it as a full document in graphc.obligation-resolution/1
under the obligation-resolution/1 digest domain. Analyze every review
and build even with all compiled units cached. A change to a timeout
changes the link receipt and host. It need not invalidate an unchanged
typed or compiled function. No store, worker wire or cached query format
changes. The new flow statement lowers before graph identity is computed.

## Agent interface and limits

Use graph.app_obligations for detached inspection. It respects the launch
policy and can inspect a draft without imposing the installation unit-test
requirement. Normal preview, install, test, run and build keep their
verification gates. On a violation return the diagnostic and outstanding
tickets at the first failing path. The required list gives role actions
and discharge gives matching declared operations. A partial application
may lack a suitable operation. Success reports peak live tickets,
acquisitions visited, path call bounds and reserved milliseconds.
The analysis follows actual helper calls and rejects recursion, more
than 100000 expression visits, depth above 192 and unsupported joins.
There is no inference of domain facts from names or natural language.
