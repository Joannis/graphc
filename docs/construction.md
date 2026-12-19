# Verified application construction

Start with the [build](../README.md#build-from-a-clean-checkout) and
[agent guide](agents.md). The examples below use the public interface and
a temporary graph. Contracts, tests and analyses share the ordinary
verification cache. A branch, a launcher policy and an execution environment
are separate inputs. A successful scoped check never discharges a stronger
publication policy.

## Phase B · Verified applications

| Milestone | Operation | What it establishes | Executable example |
| --- | --- | --- | --- |
| 29 | [`graph.verify_behavior`](rfcs/0108-application-behavior.md) | Preconditions, results, observable call order and data relationships across a typed call graph. The native replies in the model can vary independently. | [Behavior](../tests/Integration/behavior.py) |
| 30 | [Structural induction](rfcs/0109-structural-induction.md) and [storage proofs](rfcs/0110-storage-proofs.md) | Strict descent of recursive values, flat sequence contents, lexical transfers and arena budgets. | [Trees](../tests/Integration/structural_induction.py), [storage](../tests/Integration/storage_proofs.py) |
| 31 | [`graph.verify_transactions`](rfcs/0111-transactions.md) | Check histories of actual transition functions under a chosen isolation model. A crash, rollback, stale read or lost acknowledgement may change the result. | [Interleavings](../tests/Integration/transactions.py) |
| 32 | [`graph.adapter_plan`](rfcs/0112-adapter-conformance.md) and `graphc build --probe` | Compare selected real native calls to reviewed replay fixtures. An operator can gate the build on these observations while retaining the adapter assumptions. | [Conformance](../tests/Integration/conformance.py) |
| 33 | [`stdlib.coverage`](rfcs/0113-proof-coverage.md) | Inspect current proof and test evidence by published contract, package or statically reachable entry. | [Invalidation](../tests/Integration/proof_coverage.py), [installed packages](../tests/Integration/semantic_library.py) |

```sh
ctest --preset dev -R '^(api\.(behavior|structural_induction|storage_proofs|transactions|conformance|proof_coverage)|acceptance\.(standard_library|semantic_library))$'
```

### Rally acceptance application

The companion workspace in `../graphpkg/packages` contains a checked
two-player scoreboard. From that directory run `./test.sh` for an
isolated build with an exact lock, the query cache audit, standalone
adapter probes, live HTTPS and SQLite checks, and a warm versus fresh
edit. Set `SANITIZE=1` for a sanitizer build of the tools. Set `BROWSER=1`
with local Chromium and Playwright for the viewport checks. These tests
run on loopback with temporary credentials and databases.

The application checks the score transition and expected revision in
the graph. It obtains a write transaction, rereads the current revision,
writes the planned score and revision, checks the change count, commits,
and only then acknowledges success. A stale form gets HTTP 409. Two
separate clients can still request distinct changes after a refresh.

Inspect `graph.app_obligations` and `graph.app_test` in the checked project.
The named checks cover the transition, transaction model and protocol
ordering. They rely on the interpretation of SQL, the connection and commit
semantics, transport, host scheduler and OS. The interleaving model is
finite. Three standalone command probes exercise a subset of the adapter
against a disposable file. Revalidating their evidence runs zero live calls.
The package coverage query counts public contracts and omits private
helpers. None of these metrics certifies the whole service.

## Phase C · Autonomous construction

| Milestone | Operation | Acceptance example |
| --- | --- | --- |
| 34 | [Hierarchical composition](rfcs/0114-hierarchical-composition.md) | [Solve and replay a ten-operation request](../tests/Integration/hierarchy.py) with shared subgoals, checked examples and a proof at every call boundary. |
| 35 | [Counterexample-guided repair](rfcs/0115-counterexample-guided-repair.md) | [Reject a partial fix and repair a comparison](../tests/Integration/repair.py) without weakening contracts or breaking callers. |
| 36 | [Specification and abstraction synthesis](rfcs/0116-specification-synthesis.md) | [Lift a repeated constant into a shared argument](../tests/Integration/inference.py), prove original behavior and infer a contract that also covers new bindings. |
| 37 | [Proof-guided planning](rfcs/0117-proof-guided-planning.md) | [Fill the missing multiplication step](../tests/Integration/planning.py), reuse addition, then verify and replay the whole program. |
| 38 | [Continuous optimization](rfcs/0118-continuous-optimization.md) | [Revisit a stable entry across five epochs](../tests/Integration/tuning.py), including stale evidence rejection and checked rollback. |

```sh
ctest --preset dev -R '^api\.(hierarchy|repair|inference|planning|tuning)$'
```

All five operations produce proposals. The agent reviews the exact batch
and applies it through a normal transaction. No observations, measurements
or inferred formulas can change verification authority.

## Phase D · Production execution

| Milestone | Operation | Acceptance example |
| --- | --- | --- |
| 39 | [Asynchronous tasks](rfcs/0119-async-runtime.md) | [Run a cancellable tree](../tests/Integration/async_runtime.py) with isolated workers, timeouts, bounded mailboxes and live input. |
| 40 | [Durable state](rfcs/0121-durable-live-state.md) and [hot reload](rfcs/0122-live-listener.md) | [Recover a lost response](../tests/Integration/checkpoint.py) and [retain clients](../tests/Integration/live_listener.py) across promotion, rollback and migration. |
| 41 | [Typed tensors](rfcs/0124-tensor-programs.md) on [worker grids](rfcs/0123-scalar-grids.md) and [browser targets](rfcs/0125-browser-tensors.md) | [Execute batched matrix products](../tests/Integration/tensor.py) with explicit reduction order, pinned code and CPU-checked Metal. [Compare WebGPU against WebAssembly](../tests/Integration/tensor_browser.py). |
| 42 | [CPU translation validation](rfcs/0127-object-validation.md), [program coverage](rfcs/0138-program-validation.md), [linked WebAssembly](rfcs/0128-linked-wasm.md) and [device source](rfcs/0129-device-validation.md) | [Verify the object closure](../tests/Integration/backend.py) on all three supported CPU targets at two optimization levels before launch. [Review Metal and WebGPU kernels](../tests/Integration/device_validation.py) with their dispatch references. Check the [byte stream](rfcs/0134-byte-validation.md), [external calls](rfcs/0135-call-validation.md) and [ownership transfers](rfcs/0136-storage-validation.md) at the worker boundary. [Check runtime loops](rfcs/0139-loop-translation.md) through [machine registers and spills](rfcs/0140-machine-induction.md). Validate [task entries and channel wiring](rfcs/0137-task-validation.md) separately from scheduler behavior. |
| 43 | [Evidence exchange](rfcs/0130-analysis-exchange.md), [release review](rfcs/0131-release-bundles.md) and [quorum rollout](rfcs/0132-deployment.md) | [Audit on a separate store](../tests/Integration/release_bundle.py), [activate across three replicas](../tests/Integration/deployment.py), serve offline and [roll back with connected clients](../tests/Integration/replica_listener.py). |
