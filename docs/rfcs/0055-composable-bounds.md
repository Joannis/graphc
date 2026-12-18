# RFC 0055 — Invocation bounds and shared arena proofs

## Decision

Analyze the checked program that will run. A list of isolated measurements
cannot establish its peak live storage, number of calls or output volume.
This extends [semantic selection](0051-semantic-library.md) and
[verified schedules](0052-verified-dataflow.md) with `graphc.bounds/1`.
The unit is one admitted invocation on a fresh worker arena, including
argument import. A stream can keep state between invocations. These results
do not establish a bound for an entire stream, batch or operating system
process.

## Size domain

`sizes.arguments` gives one upper bound or `null` per entry parameter.
An `i64` size means an integer between zero and the supplied upper bound,
inclusive. For a flat collection, inline sequence or array, bound its
element count. Text counts Unicode scalars. A fixed array must fit.
`sizes.input_bytes` limits the immutable input snapshot and requires the
input effect. Size arguments are limited by the graph iteration ceiling,
and input by the snapshot ceiling. At least one real restriction is required.

The same domain supplies the abstract inputs, the entry assertion in
the generated body and a conjunct of the wrapper precondition when a
proof is required. An invocation outside it can fail during argument
import or at the assertion. The assertion follows import. Standalone
estimates describe a conditional domain and never edit the subject.
Absent an explicit bound, use declared inline capacity, the checked
transfer and input limits, and the guards on iteration counts. A call
receives the actual bounds on its arguments, including borrowed lengths.
A transferred result can be larger than an imported argument.

## Static analysis

The model computes upper bounds, including work on possibly failing
paths. It does not assert that a program succeeds. Overflow past the
signed 64-bit reporting range has no numeric upper bound. An independent
asymptotic classification can still survive numeric overflow.

| Metric | Meaning |
| --- | --- |
| `execution_steps` | One per evaluated node of the typed expression tree, including literal lanes and call expressions, plus one per executed iteration. Includes callees. |
| `loop_iterations` | Total trips of `fold` and `each` across all activations. |
| `calls`, `call_depth` | Calls below the entry and maximum simultaneous graph activations including the entry. |
| `comparisons` | Explicit comparison nodes plus comparator invocations in heapsort. Excludes implicit guard checks and work inside a single comparator. |
| `output_bytes` | Emitted bytes, counting at most four UTF-8 bytes per scalar. |
| `allocations` | Arena block allocations including imports. Growth of an existing block can increase its size without creating another block. |
| `input_storage` | Descriptors, slots and buckets for argument import. |
| `temporary_memory` | Peak additional arena bytes, including returned storage, excluding argument import. |
| `auxiliary_memory` | Peak arena bytes including import. |
| `complexity`, `memory_complexity` | Asymptotic upper classes for graph work and arena storage. |

Sequence adds cumulative metrics and takes the maximum call depth.
Add the condition and take the componentwise maximum of the two branches.
For a loop, account for the source and initial value once. Multiply the
body by its trip bound. Analyze iteration-dependent state with arbitrary
prior content. The simple additive recurrence `next = state + delta` can
use a nonnegative bound on `delta` independent of the prior state, with
checked multiplication and addition. A potentially wrapped result cannot
justify a small allocation.

Track newly retained bytes `L` and peak `P`. For sequential pieces the
combined peak is `max(P1, L1 + P2)` and retained bytes add. For `k > 0`
repetitions use `P + (k - 1) L`. Zero repetitions incur no body cost.
The ownership checker identifies lexical cleanup. A closed call returning
inline data without mutable arguments cannot retain new arena storage.
For a returned owner or mutable argument, allow retained storage to survive
into later calls. The import charge is paid once per entry argument.

A block costs `GC_DESCRIPTOR_BYTES + capacity * gc_cost(format)` using
the runtime layout, including the two bucket slots per reserved hash
entry. A direct lexical allocation starts empty. Bound successful growth
by all attempted additions, ignoring deletions and duplicates, and by
all explicit reservations. A growing block with new minimum `m` has old
capacity at most `m - 1`. Its non-exact resize is at most
`max(m, 2 * (m - 1))`. The maximum over the initial reservation, growth
and subsequent reservations can conservatively be charged for the entire
scope. Nested imports and growth through an untracked mutable loan have
unknown storage cost.

For asymptotic comparisons, `n` bounds variable sequence lengths, sizes
and trip counts. Constants have degree zero. Use pairs `(degree, log_power)`
for `O(n^degree log(n)^log_power)`. Addition takes the lexicographic
maximum and multiplication adds the pairs. The graph work model includes
typed steps, comparator calls, bulk byte writes, UTF-8 conversion and
extensions. Heapsort on `n > 1` items performs at most
`3 n floor(log2(n))` comparisons, from at most `n/2` construction sifts
and `n - 1` extraction sifts of at most two comparisons per level.
Unmodeled hash operations, variable comparator work and opaque providers
leave relevant metrics unresolved. The model excludes implementation
details such as descriptor lookups, relocation, OS scheduling, and code
generation. It cannot certify machine instruction counts, stack use,
elapsed time or energy. A test observation never discharges a bound.

## Queries, selection and replay

- `resource_summary` uses a checked function and abstract input, argument
  and length bounds. It returns result shape and cost. It recursively
  requests the same query for callees. `library_bounds` validates the
  entry domain, limits expanded work and includes argument import.
  Both use version 1 plus the implementation and runtime layout stamps.
  Reject recursion and stop at 64 active functions, 4096 expanded calls,
  depth 192 or 262144 visited expressions. Unknowns propagate into hard
  constraints. No application-wide library version is involved.
- `stdlib.estimate_resources` accepts an implementation, a local function
  or a composed entry. `stdlib.get_evidence` inspects the existing cache
  unless `verify` is explicitly requested. It distinguishes derived,
  partial, unknown and unevaluated analyses. A pin identifies the subject,
  model, key over query identity and validated inputs, and result artifact.
  `library_resource` can still project a formally proved peak for a fresh
  entry under its checked domain.
- Selection enforces hard limits before scoring objectives. Whole-program
  limits include wrapper guards, shared inputs and every reached call.
  A step limit applies to one activation of that callee body with the
  shapes supplied at its actual site. It includes nested calls and
  excludes the caller's argument import and calling expression. Per-site
  records follow the exact order of the verified wiring. Step checks
  cannot replace an aggregate check. Report a failing site by index.
- `memory_analysis`, `execution_analysis` and `complexity_analysis` require
  an upper bound on the corresponding metric. `resource_analysis` requires
  all twelve modeled bounds. `memory_bytes` is an available budget
  assumption. A maximum on consumed bytes is a separate constraint.
  Unproved behavior, provider assumptions, missing required tests and
  unestablished capacity remain obligations.
- `graphc.resolution/3` requires `bounds` when sizes, resource analysis,
  modeled hard limits, resource objectives or explicit arena expansion
  influence a decision. A schedule is identified by `request.steps`.
  Reconstruct and check the exact wrapper, bound pin, aggregate and step
  limits, proof and other evidence on replay. Reject downgrades and stale
  premises. Older unbounded manifests remain readable. The
  `library_resolution` query advances to revision 3. The worker ABI,
  SQLite schema and existing package bytes are unchanged.

## Formal verification in a shared arena

A fresh-entry peak theorem still cannot be used as a summary in an
arbitrary arena. An optional contract field `arena_calls` lists one to
eight sorted, distinct UUIDs from the contract assumptions. Each must
supply the sole premise for a closed, directly called memory function
with inline arguments and result, no callees and no provider. Require
the normal standalone proof. Recheck the actual typed body at each
selected call site in the caller's symbolic arena, with its path guard,
input and output cursor. Check the callee precondition there. Never
assume the fresh postcondition or equate two such calls solely because
their arguments agree.

The caller is itself a fresh entry with inline arguments and return.
Reject shared proofs with collection transfers, induction, generic
derivations or unmodeled storage operations. A declared arena floor
enters the wrapper precondition. Requested peak and output maxima also
enter the postcondition for expanded calls. Only the formal verifier can
establish this statement. The result records `memory_scope: fresh_arena`
and the expanded obligations. It cannot be reused as a normal summary.
The contract and SMT queries (revisions 11 and 10) share the same checks
and observe implementation changes even if the standalone law is unchanged.

[Worker tests](../../tests/Integration/resource_bounds.py) cover two
buffered writes, a shared vector, heapsort and retained UTF-8 storage.
[Invalidation tests](../../tests/Invalidation/Bounds.cpp) exercise call
edits, limit handling and cache-disabled replay. The
[shared arena test](../../tests/Verification/Memory.cpp) puts the second
allocation under pressure and compares the solver and exported SMT.
