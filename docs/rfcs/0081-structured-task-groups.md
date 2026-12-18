# RFC 0081 — Structured task groups for pure commands

## Decision

An invocation can own a bounded graph of parallel calls. The graph
determines which values a job can observe, which failures take priority
and which calls must finish before the invocation can return. The runtime
owns the processes and pipes. Programs cannot retain them across calls.

A `function` declaration can supply `tasks` instead of `body`. This
example uses batch bindings. Both producers take one integer and return
an integer. The join receives their two integers in the given order.

```json
{
  "interface": {"params": ["i64"], "result": "i64"},
  "effects": [],
  "tasks": {
    "format": "graphc.tasks/1",
    "workers": 2,
    "deadline_ms": 2000,
    "channel_bytes": 16,
    "spawn": [
      {"channel": "left", "call": "$scale", "args": [["arg", 0]]},
      {"channel": "right", "call": "$offset", "args": [["arg", 0]]}
    ],
    "join": {"call": "$sum", "args": [["channel", "left"], ["channel", "right"]]}
  }
}
```

`graph.describe` with `topic=tasks` returns a complete executable batch.
`graphc init --template tasks` and `graph.app_init` create the same
checked example in a `graphc.app/2` command project. No additional
execution grants are needed.

## Semantics

* Declare 1–16 producers and exactly one join. Each job calls an
  ordinary GraphC function, including a direct package import. The
  entry and every job require pure by-value signatures. The existing
  checker enforces the same restriction down the call graph. Arena
  owners, loans, input, output and external capabilities are excluded.
* Each channel has one sender and at least one receiver. Arguments
  refer to an entry parameter or a complete earlier channel value.
  Multiple consumers can copy the same value. Forward references,
  cycles, discarded jobs and equal-width type mismatches are errors.
  Every producer therefore has a path to the join.
* A job with `cancel_on_error: true` returns a Result. Its channel
  carries just the success value. The error type must equal the entry
  error type. A failed job propagates its error directly to the entry,
  even when the success widths differ. An ordinary Result channel
  carries the whole value. Checked applications must still account for
  its use under [the application policy](0072-application-obligations.md).
* Jobs become ready as their inputs arrive. A guard failure or propagated
  error cuts off later jobs, including any speculative work already in
  flight. Earlier jobs still decide the outcome in declaration order.
  A faster later failure cannot win. Failure to establish isolation,
  a broken reply, cancellation or expiry aborts execution. None of those
  conditions creates a GraphC value.
* `workers` is a limit of 1–8 live jobs. `deadline_ms` is a required
  monotonic deadline of 1–60000 ms per case, including the join.
  The supervisor's wall clock limit also covers linking and the full
  batch. A request can schedule up to 256 launches including joins.
* Optional `channel_bytes` limits the sum of all producer result widths
  times eight, including tags and inactive Result slots. Its default
  and maximum are 8192. This logical frame budget excludes pipes,
  process images, scratch storage, entry arguments and the join result.
  The sequential resource model reports `unresolved: task_group`. It
  cannot establish a bound for speculative jobs or host memory.

## Proof and execution boundary

Store the declaration with a canonical chain of typed `let`, `call` and
guarded Result operations. Check the exact expansion and edges even on
raw imports. An application can use existing per-call proof assumptions,
[guarantee projections](0079-guarantee-projections.md) and
[obligation summaries](0080-obligation-summaries.md) on that chain.
Proofs cover GraphC results and guards under the stated assumptions.
They provide no claim about scheduling, speed, host faults or meeting a
wall clock deadline. Tests run the actual scheduler.

An entry-only ABI facet prevents ordinary calls, including a cached
caller after its target becomes a group. Exclude groups from module
exports, implementation bindings, C headers, service adapters and native
links. A task may call regular pure helpers. Nested groups are excluded.
MLIR emits one fixed frame adapter per distinct job target under the
entry's UUID. Each adapter charges the entry's call depth. There is no
ordinary host entry for bypassing the scheduler. The runtime receives
only checked offsets, widths, counts, flags and UUID-derived symbols.

Both the linked command and `graph-runner` use the same POSIX scheduler.
After linking, a single-threaded coordinator starts a separate child
for every job. The coordinator never invokes generated functions. The
child disconnects stdin, redirects stdout to a private reply pipe and
closes inherited scheduler pipe ends. On filtered Linux workers, every
child installs the unchanged pure [syscall filter](0020-worker-filter.md)
before calling generated code. Failure to install it fails closed.
macOS workers use process isolation. A standalone executable runs under
the caller's OS authority, as for other linked commands.

The coordinator requires exactly one fixed-size reply, EOF and successful
child exit before publishing a value. Even after EOF it checks for exit
without blocking past the deadline. On failure it stops and reaps all
remaining jobs before returning. SIGINT and SIGTERM cancel the group.
The parent supervisor uses a private worker process group so it can also
terminate descendants if the coordinator fails to respond. Standalone
commands return status 2 for a guard, 124 on timeout and 130 on cancellation.
No incomplete result reaches stdout.

## Identities and observations

* GraphC semantics 17 and target ABI 11 introduce the entry marker and
  frame adapters. Packages require semantics 17 only when using the new
  form. Existing package identities retain their previous minimum.
* `type_check` revision 11 checks the schedule and emits the canonical
  expression and entry marker. `mlir` revision 9 emits adapters.
  Changing only worker count or deadline preserves the typed value
  body, dependent value proofs and objects. The resource facet protects
  scheduling edits with specification access.
* Worker protocol 13 adds a nullable schedule and three unsigned bytes
  per successful task case for started, peak and cancelled jobs.
  The worker and supervisor validate schedule and reply bounds.
  `run_test` revision 12 observes the declaration and worker stamp.
  A changed schedule rechecks the affected execution evidence. A cached
  result contributes no execution counts.
* `task-schedule/1` hashes the resolved plan without source labels.
  `task-artifact/1` binds the object set to all included entry UUIDs
  and their lowered plans. An executable also has its own byte digest.
  No store migration is required.
* `tasks_started` includes the join. `tasks_cancelled` counts started
  jobs discarded while still tracked. `tasks_skipped` counts unstarted
  jobs. `parallel_groups` counts invocations with multiple outstanding
  child processes. These observations cannot establish CPU utilization.
  A linked command accepts `--task-stats` as its first
  option and prints a separate JSON receipt to stderr.

The [runtime tests](../../tests/Unit/TasksTest.cpp) require a pair of
producers to exchange signals before either can finish. The
[application tests](../../tests/Integration/tasks.py) exercise package
imports, warm and uncached builds, typed error propagation, early
cancellation, deadlines, guard provenance and both execution hosts.
