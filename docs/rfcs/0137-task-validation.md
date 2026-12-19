# RFC 0137 — Check scheduled channels and compiled task entries

## Decision

CPU translation validation revision 9 covers the public frame entries
of a [structured task group](0081-structured-task-groups.md). Check the lowered
schedule against the typed sequential expression first. For each distinct
producer or join target, check its actual scheduler entry on **all**
canonical argument frames. This includes tasks whose results are discarded
after a prior error. A group can use the LLVM IR, object or combined
backend stages. It needs the original task declaration and an unrestricted
input domain.

## Interpretation

Derive the frame for every call from argument indices, lexical bindings and
typed widths in the reference body. Check target, argument order, source
channel, payload offset and width, output width, reservation and host limits.
Match each conditional error branch to its binding. For a cancelling job,
the success channel begins immediately after the tag. Its error branch
must propagate the same error to the enclosing Result. Every declared
callee must appear in this proof.

A worker invokes a two-pointer frame wrapper for its target, including
scalar functions. Use the same LLVM and machine interpreters as ordinary
entries with this precise convention. Check the exact global definition
set of every module. The scheduler wrappers live in the group module.
A sibling reference in that module may remain outside this task's closure.
Executing a call into an absent module rejects the proof.

On x86-64 preserve a wide unsigned quotient across a 32-bit register move
when the numerator's upper half is identically zero. For positive divisors
the quotient is bounded by the numerator. For a zero divisor retain the
exact truncated bit-vector value and the separate processor trap obligation.

## Evidence and invalidation

Use a tracked `validate_task_entry` query keyed by group, target function,
stage, compiler target and solver identity. It reads the group's typed
wrapper module and the selected task closure. It uses no deadline, worker
count or unrelated sibling body. The aggregate query additionally reads the
declaration. It requires the union of all checked modules to equal the exact
group closure with consistent digests. The analysis policy recomputes the
`task-schedule/1` digest and matches the object pins at publication. The
existing signed cache format can carry the parameterized subquery.

Report `task_group`, `checked_wrappers`, individual evidence references and
`scheduler_checked:false`. Peak modeled stack bytes refer to the largest
individual job. A failing wrapper has a `failed_task` and may have a
`task_counterexample` in that task's argument space.

Assume the scheduler starts only the described jobs, copies valid frames,
commits outcomes in declaration order, propagates guards and errors as
specified and isolates cancelled jobs. Deadlines, process failures, fairness,
total resources and the scheduler implementation remain outside the
translation proof. The group has no direct public sequential wrapper.

## Tests

`api.task_validation` exercises six CPU configurations, repeated targets,
compound values, cancellation, guards, schedule-only edits, worker-body
edits, cold and warm runs, and isolated execution under policy. Mutation
tests exchange equal-width channels and damage a task result while leaving
the sequential implementation unchanged. The damaged code is never run.
