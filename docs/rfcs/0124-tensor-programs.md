# RFC 0124 — Typed tensor programs and reviewed device placement

## Decision

Use a protected `graphc.tensor/1` environment for a finite program over
dense row-major buffers. The kernel bodies remain ordinary typed GraphC
functions. They keep their individual contracts, evidence, selections and
object dependencies. The environment records a unique sorted interface
edge to each referenced function. Installation, verification, package
archive and protected-edit checks apply. No new scalar ABI is required.

The [agent example](../agents.md#run-a-tensor-program) stages an affine
layer with two reusable kernels. Input descriptors contain a scalar
`type` and a `shape`. Axes start at zero. Each extent is an integer
1–65536 or a dimension name. An empty shape represents one scalar. Names
bind at inputs, repeated names must agree and later shapes may reference
only bound names. Declaration checking rejects statically impossible
shapes. Every concrete specialization checks the remaining constraints.

`args` indexes the input buffers, then results of preceding steps.
`outputs` selects ordered results. No alias writes or implicit coercions.

| Step | Semantics |
| --- | --- |
| `map` | Apply `kernel` at each output point. Align trailing axes, broadcast singletons and missing leading axes. |
| `transpose` | Output axis i reads source axis `axes[i]`. Require a complete permutation. |
| `reshape` | Preserve the flat sequence and element count with the new `shape`. |
| `broadcast` | Expand to `shape` by the same trailing-axis rule. |
| `reduce` | Remove `axis`. Apply a binary endomorphism `kernel` in explicit `order`. |
| `matmul` | Broadcast leading batches of M×K and K×N. Compute each `product` over the contracted axis, then reduce with `kernel` and `order`. |

`left` starts with the first value and combines remaining elements in
sequence. `tree` combines adjacent pairs at each level, carrying an
unpaired final element. A singleton passes through. No assumption of an
identity, associativity, floating point reassociation or fused operations
is implicit. Exact pure scalar parameter types and scalar results are
required. Reducers preserve the element type.

## Lowering, resolution and execution

`tensor_layout` revision 1 reads the environment and each kernel's ABI,
effect and type-layout facets. The `graphc.tensor-layout/1` result includes
concrete bindings, types, iteration domains, per-source strides and costs.
A zero stride repeats an element. Reductions move the contracted axis to
the innermost iteration. Replacing a kernel body with an unchanged signature
can reuse this layout. Inspect its inputs with `graph.explain`, using
`request.shapes` for a specialization.

`graph.tensor_plan` validates the committed snapshot under the launch
policy, including reproduction pins where required. It checks active
resolutions, compiles each selected closure and emits a
`graphc.tensor-plan/1` manifest. The plan digest covers the layout, source
revision, concrete placement, object and shader pins, kernel revisions,
policy, target, worker and executor implementation. It excludes input
values and unrelated graph state. The policy is rechecked at each launch.
`if_plan` fails closed on a different binding. The executor regenerates
the checked layout and compares it before using any strides.

Choose CPU by default. Select `metal_checked` (also `metal`) on Apple
platforms. `auto` tries Metal for eligible computation steps with at least
256 calls. This threshold is a heuristic. Device availability and numerical
agreement are checked at execution. A mandatory backend failure, timeout,
guard or disagreement fails the run. Layout operations run on the host.
Pass `devices` for an explicit partition with one entry per step.

The host normalizes all input words, computes strides and issues
[bounded grids](0123-scalar-grids.md) to child workers. Every device lane
has an independently executed CPU reference using the pinned CPU closure.
Report calls, grids, reference comparisons and observed hardware separately
from compilation and verification work. No tensor result is a cache hit.
A guard includes the zero-based scalar call within its step across tiles
and reduction levels. No partial result is returned.

## Scope and trust

Support 1–8 inputs and outputs, rank 0–6, 1–32 stages, at most 65536
elements per dense buffer, 262144 materialized graph elements, 262144
iteration points per step, 262144 scalar calls, 256 grids and 32768
returned elements. Transfer, worker and transport limits also apply.
An absolute deadline covers materialization and all grid executions.
The host owns checked intermediate arrays and temporary contraction data
outside the worker arena. The native host releases consumed arrays after
their final stage use and retains exported buffers through result assembly.
Each repeated argument counts as a use. The materialization limit still
counts the entire plan, even when storage is released early.

Host memory, number of copies and GPU transfer
cost are separate from scalar kernel resource evidence.

These are typed layout checks and per-execution comparisons. Correctness
of indexing and reduction scheduling still depends on the trusted host
executor. A scalar proof alone establishes no whole-program numerical
accuracy or performance bound. The [integration test](../../tests/Integration/tensor.py)
compares batched products with an independent loop, observes non-associative
order and a second-tile guard, changes code across snapshots and compares
warm and uncached results.
