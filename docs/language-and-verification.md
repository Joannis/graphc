# Language and verification guide

Start with the [build](../README.md#build-from-a-clean-checkout) and
[agent setup](../README.md#use-graphc-in-codex-or-claude-code). For a tool's
schema use `build/dev/graphc tools graph.METHOD`. For an example payload
ask `graph.describe` for the topic in the tables. The links in the first
column give the authoring steps. Each last-column link opens an executable
integration test that uses the agent interface.

## Language and compiler

| Task | Topic and entry point | Supported boundary | Example |
| --- | --- | --- | --- |
| [Match variants](agents.md#match-an-algebraic-value) | `types`, `match` | Named case fields, direct recursive children and exhaustive arms. Recursive values have explicit node capacity within 64 words. | [Trees](../tests/Integration/variants.py) |
| [Pass functions](agents.md#pass-a-function) | `callbacks`, `apply`, `map`, `filter`, `reduce` | Lexical lambdas and partials. Runtime selection uses a closed set of typed alternatives with captured fields. | [Closures](../tests/Integration/callbacks.py) |
| [Instantiate templates](agents.md#instantiate-a-semantic-template) | `generics`, `graph.instantiate` | Check ownership, effects, dimensions, precision and concrete callbacks. Prove supported laws on pure operations over discrete inline values, including called helpers. | [Generics](../tests/Integration/specializations.py), [compound laws](../tests/Integration/compound_laws.py) |
| [Differentiate](agents.md#differentiate-a-numerical-function) | `differentiation`, `graph.differentiate` | Forward and reverse gradients, partials, JVP and VJP on pure floating products. Derivatives follow the selected branch. | [Forward](../tests/Integration/differentiation.py), [reverse](../tests/Integration/reverse_ad.py), [refresh](../tests/Integration/derivative_refresh.py) |
| [Offload a batch](agents.md#run-a-gpu-kernel) | `gpu`, `graph.compile`, `graph.execute` | Independent homogeneous i32, u32 or f32 [product rows](rfcs/0101-gpu-products.md) through the MLIR GPU dialect. Metal runs in a worker. Export WGSL or [check WebGPU against WebAssembly](agents.md#check-webgpu-against-webassembly). Require reference comparison for floating results. | [Devices](../tests/Integration/gpu.py), [checked browser batch](../tests/Integration/webgpu.py) |
| [Build for a browser](agents.md#run-a-graphc-application-in-the-browser) | `wasm`, `graph.compile`, `graph.app_build` | Linked Wasm plus JS adapter for inline values and byte streams. No native calls or host grants. | [Browser](../tests/Integration/wasm.py) |
| [Optimize from workload data](agents.md#select-or-specialize-from-an-observed-workload) | `pgo`, `graph.profile`, `graph.optimize` | Compare native timings only after proving graph equivalence. Pin selection and guard specializations with the original fallback. | [Profiles](../tests/Integration/pgo.py) |
| [Reload an application](agents.md#update-a-running-application) | `live`, `graph.live_start`, `graph.reload` | Transfer typed state at an event boundary. A layout change requires an explicit migration. Handles remain session-local. | [Handoff](../tests/Integration/live.py) |

## Verification and correctness

| Task | Topic and entry point | What success covers | Example |
| --- | --- | --- | --- |
| [Challenge a contract](agents.md#challenge-a-specification) | `adequacy`, `graph.adequacy` | Check the admitted relation and optional intent independently of the body. `determinate` alone cannot establish developer intent. | [Weak contracts](../tests/Integration/adequacy.py) |
| [Infer facts](agents.md#discover-inductive-or-intermediate-facts) | `invariants`, `graph.discover_invariants` | Prove generated checkpoints for an outer loop or facts at closed sites. Check the exit claim separately. | [Induction](../tests/Integration/invariants.py) |
| [Check emitted code](agents.md#validate-the-lowering) | `translation`, `graph.validate_translation` | Compare returns and first guards with target-specific LLVM IR and optionally the CPU object closure or [linked WebAssembly](rfcs/0128-linked-wasm.md). The native linker and execution environments remain trusted. | [Translation](../tests/Integration/translation.py), [objects](../tests/Integration/backend.py) |
| [Check sequences](agents.md#check-event-sequences) | `temporal`, `graph.verify_temporal` | Reachability and fair progress on the stated event alphabet, or symbolic induction for safety. | [Lassos](../tests/Integration/temporal.py) |
| [Trace data across boundaries](agents.md#trace-classifications-through-packages) | `information_flow`, `graph.information_flow`, `graph.app_obligations` | Enforce declared classifications and report trusted native clears through application and package calls. | [Packages](../tests/Integration/information_flow.py) |
| [Check storage](agents.md#check-crash-consistency) | `crash_consistency`, `graph.verify_crash_consistency` | Check interrupted writes, torn cells and repeated recovery in a storage model with explicit barriers. | [Journal](../tests/Integration/crash_consistency.py) |
| [Check delivery](agents.md#check-repeated-and-reordered-delivery) | `distributed`, `graph.verify_distributed` | Check a finite workload against its reference under bounded retries, duplication, loss and reordering. | [Replicas](../tests/Integration/distributed.py) |
| [Check a proof elsewhere](agents.md#export-and-check-an-executable-proof) | `certificates`, `graph.certificate`, `graph.check_certificate`, `graph-proof` | Verify a discrete executable contract against a trusted theorem pin without solver search. | [Proofs](../tests/Integration/certificates.py), [trees](../tests/Integration/tree_proofs.py) |

A tool returning a valid JSON reply may still report a failed obligation.
Inspect the specific status, model assumptions and counterexample. An
unsupported operation, unproved annotation, expired budget or open search
frontier provides no permission to accept a candidate. Use `graph.explain`
to inspect query dependencies. Check execution and reuse counters separately.

## Fit a line

The [training example](../examples/fit.py) uses the MCP interface to
specialize squared error for two coordinates and the chosen precision.
The second coordinate is always one, so the two weights are the slope
and intercept. The inputs come from the line y = 2x + 1 at x = −1 and
x = 1. A lexical lambda squares the residual of a dot product.

```sh
python3 examples/fit.py --bin build/dev
python3 examples/fit.py --bin build/dev --precision f64
```

GraphC differentiates with respect to features, weights and target in
one reverse pass. The update function takes the gradient field `d1` for
the weights, multiplies it by the learning rate and subtracts it from
the old state. Its action is the loss before that step. The three
passes give the following results with these exactly representable inputs.

| Pass | Rate | Losses in event order | Weights after the pass |
| --- | ---: | --- | --- |
| 1 | 0.125 | 1 and 9 | [1, 0.5] |
| 2 | 0.25 | 0.25 and 2.25 | [2, 1] |
| 3 | 0.25 | 0 and 0 | [2, 1] |

Between the first and second pass, a reviewed reload changes the learning
rate and preserves the weights. The program checks the new step against
an attached fixed-point example. It replays the last four steps with the
original input states and with the cache disabled. Use `--metal` on a Mac
to compare those four rows against device execution. Independent GPU
lanes require explicit input states.

With `wasm-ld` and a WebGPU browser, export a checked f32 batch.

```sh
work=$(mktemp -d)
python3 examples/fit.py --browser webgpu --output "$work/fit"
python3 -m http.server 8000 --bind 127.0.0.1 --directory "$work/fit/browser"
```

Open `http://127.0.0.1:8000/` and enter the printed `batches` array.
The checked device response should have the same four rows as `expected`.
For a single update use
`[[{"x":[-1,1],"y":-1},[1,0.5]]]`. It returns loss 0.25 and new weights
[1.25, 0.25]. Use `--browser wasm` for the CPU-only page, which accepts
one argument array without the outer batch dimension. See
[the live comparison](../tests/Integration/training.py) for all four
execution paths. These observations concern the selected points and
precision. They establish no general convergence or rounding bound.

## Completion tracker

[Run the example](../examples/completion.py) to exercise a single graph
through several of these operations. The Python process drives MCP, reads
reports and invokes a standalone checker. The state transition, reference
and storage plan are GraphC functions. The protocol and storage models
need no real network or disk faults.

```sh
work=$(mktemp -d)
python3 examples/completion.py --bin build/dev --output "$work/tracker"
build/dev/graphc verify "$work/tracker/tracker.sqlite" --policy-file "$work/tracker/policy.json" --verbose
```

The example writes a [launch policy](rfcs/0102-analysis-policy.md) with
seven required analyses and the reviewed contract revision. The second
command checks the updated graph under that same policy. In production,
review the models independently and protect the file outside the draft.

1. The merge takes two unsigned bytes, an incoming report and the old
   completion mask. A weak promise to include the incoming bits allows
   extraneous bits. `permitted_by_weak_contract` shows a concrete example.
   The checked contract requires the exact union on all byte inputs.
2. In two discarded drafts, moving acknowledgment before synchronization
   permits a lost update. Replacing union with XOR permits a duplicate to
   undo a completion. The example expects `invalid_recovery` and
   `duplicate_effect`, respectively.
3. The models start empty and consider reports 1 and 2. Temporal progress
   assumes each report recurs infinitely often. The retry model allows up
   to two attempts and one lost request or reply. The two-replica check
   explores reordering separately with one send and no loss. The storage
   model allows repeated reports, byte-atomic persistence and crashes
   around a successful sync. These results have separate artifact digests.
4. After the first event, the example reverses the operands of the merge,
   verifies the new closure and reviews a live reload. State 1 survives.
   Job 2 then triggers readiness at state 3. Cache-disabled verification
   must produce the same five artifacts as the updated graph.
5. The old certificate cannot certify the revised implementation. The
   example obtains the new theorem pin from the reviewed graph and exports
   a new proof of the merge contract. To recheck the file elsewhere, pass
   that independently obtained pin to the checker.

```sh
build/dev/graph-proof "$work/tracker/exact.json" --expect "$TRUSTED_THEOREM_DIGEST"
```

Keep the expected pin on the consumer side. Taking it from an untrusted
proof document would let its author choose the theorem to be checked.
The checker needs neither the SQLite store nor a solver. See the
[proof format and limits](rfcs/0098-certificates.md).

### Browser and device checks

With `wasm-ld` available at configure time, export the same transition
and serve only the browser directory. Use a fresh output directory.

```sh
python3 examples/completion.py --bin build/dev --output "$work/web" --browser
python3 -m http.server 8000 --bind 127.0.0.1 --directory "$work/web/browser"
```

Open `http://127.0.0.1:8000/`. Enter `[1,0]` as the arguments, then
`[2,1]`. The action changes from false to true. Each invocation gets its
old state explicitly. Browser execution uses a fresh instance each time.

The ordinary integration suite runs available live targets. Require
Chromium for the browser check and a Metal host with Chromium WebGPU
for both GPU backends using the following commands.

```sh
python3 tests/Integration/wasm.py --bin build/dev --require-browser
python3 tests/Integration/gpu.py --bin build/dev --require-gpu
python3 tests/Integration/webgpu.py --bin build/dev --require-gpu
python3 tests/Integration/training.py --bin build/dev --require-gpu
```
