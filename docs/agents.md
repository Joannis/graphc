# Agent interface v2

The public C++ entry point is [Session::call](../include/graphc/API/Session.h).
It takes an operation name and a Value object. `Session::tools()` returns the input
schemas shared by both transports. GraphC uses UTF-8 JSON with exact integers
from `-2^63` through `2^64 - 1` and finite binary64 decimal or exponent tokens.
Use a client that preserves integer precision and the distinction between `1`
and `1.0`. Duplicate keys, unmatched surrogates, nonfinite numbers and trailing data fail.
Requests are bounded to 1 MiB and nesting depth 96.

## Start an agent workflow

Call `graph.workflow` with `intent: "overview"` to see the entry points.
Read `graph.branches` and `graph.requirements` to identify a committed view and
the operator's policy. On a committed view pass its `snapshot` number. On a
draft pass its `tx` and the current semantic `revision` digest. Use the same
pins for discovery, impact, verification and release planning.

1. Choose `discover` with a typed signature and examples, or with a semantic
   `stdlib.find` request for checked guarantees and hard resource limits.
   For an exact registered capability, supply its key and concrete types
   directly in `request`. For example, with `snapshot` set to an installed
   view, send:

   ```json
   {
     "intent": "discover",
     "snapshot": 2,
     "request": {"capability": "encoding.base64_encode", "input": {"view": "bytes"},
                 "output": "string", "effects": "memory"},
     "examples": [{"args": [{"hex": "fbff"}], "expected": "+/8="}]
   }
   ```

   Use `params` for several arguments. Omit `effects` for a pure operation.
   Supply examples or a checked contract. Inspect candidate IDs and reasons.
   A repeated request checks the same pinned view. If several candidates
   qualify, pass an explicit `id`.
2. Choose `specify` to propose a contract. Use `implement` to attach known
   answers or preview an approved local package install. Use `implement`
   or `modify` with a batch of explicit GraphC edits when code is needed.
   Use [`repair`](#move-routine-decisions-out-of-the-model-loop) to prepare
   and check a contract-guided fix on a draft.
   Inspect impact, then use `graph.stage_review` and `graph.verify` on the draft.
   Commit separately after review.
3. Choose `optimize` for a checked candidate or `release` for a review of a
   committed program. Independent review, the launch policy and artifact
   generation remain separate operations.

`graph.context` takes `snapshot`, a short `task`, `budget` and `tokenizer`.
Supply `ids` to pin the subjects. Read `required_remaining` before relying on
a page and pass `next` as `cursor` to continue on the same connection. When a
tokenizer is unavailable, the response accounts conservatively by UTF-8 bytes
including the MCP result envelope. Request implementation bodies explicitly.

Use `graph.verify_stage` with a revision pin and `run: true` to distinguish
structural, affected, integration, adversarial and release verification.
The output identifies fresh work and reuse. Use an immutable committed snapshot
for release checks. Keep release evidence bound to its revision.

For local coordination, `graph.work` groups independent functions and reports
active owners on the pinned branch. Use `graph.claim` with an idempotency
`request_id`. Pass the returned claim to `graph.begin` in the `claims` array
and renew it while needed. A reviewer can replay `graph.merge_preview` using
`graph.merge_reviewed` with the exact source, target and review digest. Configure
preview and stage tools on distinct operator-selected allowlists.

Use `graph.budget` to check a reviewed per-function budget. With
`observe: false`, inspect its limits without starting timing work. A required
budget with missing evidence blocks the ordinary verification gate. A launcher
may enable `graph.experiment` with `--experiments` and a separate local journal.
Each explicit advance is bounded and returns evidence and possible changes for
independent review.

See the protocol RFCs for
[workflows and context](rfcs/0159-agent-workflows.md),
[compact capability reuse](rfcs/0173-compact-capability-reuse.md),
[verification stages](rfcs/0160-progressive-verification.md),
[coordination](rfcs/0161-agent-coordination.md),
[engineering budgets](rfcs/0162-engineering-budgets.md) and
[experiments](rfcs/0163-bounded-optimization-experiments.md).

## CLI

Use `graphc --help` for a JSON command catalog, `graphc COMMAND --help` for
syntax and flags, and `graph-mcp --help` for server options. These one-shot
requests open no database. Paths beginning with a dash require a directory
prefix, for example `./-draft.sqlite`. To select a branch named `-draft`,
use `--branch=-draft`. Structured graph operations accept that name directly.

- `graphc tools` prints the operation catalog. Append a method such as `graph.mutate` for one input schema.
- `graphc call DB graph.search --args '{"kind":"function"}'` supplies one JSON
  object without reading stdin. Omit `--args` to read a piped or redirected
  object, including multiline JSON. A terminal or empty stdin defaults to `{}`.
  Prefer stdin for sensitive arguments and requests above the OS command line limit.
- `graphc session DB` reads newline-delimited objects of the form
  `{"op":"graph.search","args":{"kind":"function"}}`. Each line yields one JSON
  result or a diagnostic with `error`, `message` and `node`. Keep the process alive
  to retain draft handles.
- `graphc preview DB < changes.json` checks a batch without staging or committing it.
  It reports a semantic diff, compilation candidates and changes to cached
  evidence. Supply the returned `review` as `if_review` in the apply request.
  For additions, reuse any returned `refs` and [generated IDs](rfcs/0031-batch-review.md).
- `graphc apply DB < changes.json` opens a transaction, stages the `changes` array
  and verifies before committing. Supply optional `branch`, `refs`, `if_review` and `if_base` (local
  snapshot number). Set `summary_only: true` to replace per-change rows with a count
  and keep assigned IDs. On failure no draft survives the process. See the
  [complete example](../examples/increment.json).
- Preview and apply also accept a [refactoring plan](#refactor-a-graph)
  containing `steps`. Omit `tx` and `preview` in these one-shot commands.
- `graphc verify DB --policy tested --verbose` verifies an existing main branch.
- `graphc run DB --entry NAME -- 42 true` invokes a named function in the
  isolated worker. `graphc build DB --entry NAME --exe NEW_FILE` produces
  a standalone command. Either accepts a stable `--root UUID` selector.
  See [native commands](rfcs/0014-native-applications.md).

Common launch options for call, session, preview, apply and graph-mcp are `--policy`
(default, tested, critical, release) or `--policy-file FILE`, `--no-cache`, `-O2`, `--jobs N` for 1–16
parallel workers, `--timeout-ms N` for the worker,
`--solver-ms N` and `--solver-rlimit N` per solver check and
`--allow-spec-changes` for a trusted specification
editor. `graph.describe` with `topic: "policy"` reports the configured
[worker isolation](rfcs/0020-worker-filter.md). Timeouts are positive and at most 60,000 ms. Select a single policy.
Duplicate policy arguments fail before the database opens. Launch configuration is trusted.

Launch `graph-mcp --proof-gated-edits` to require attached proofs before
staging semantic changes. Failed stages leave the draft available for a
smaller or corrected batch. Inspect `proof_gate.failure` for the obligation
and its verifier result. Use `graph.preview` for a structural review, then
stage with `graph.stage_review` or `graph.batch`. Publication still runs the
full policy. See [proof-gated edits](rfcs/0158-proof-gated-edits.md).
Do not grant an untrusted client the ability to replace binaries, edit the database,
select its permissions or control the launcher.

For live external calls the operator supplies `--capabilities FILE` to
`graph-mcp`, `graphc session` or `graphc call`. The client must opt in on
each `graph.execute`. Keep this option off for clients that should only
replay recorded responses. An enabled client can request any granted
operation through a matching graph, including a draft. A provider may
perform real I/O even if the request eventually fails.

## MCP stdio

Clients using the 2026-07-28 protocol can negotiate [MCP Tasks](rfcs/0156-mcp-tasks-stdio.md)
to poll eligible execution and verification calls. A client may also receive
[shared verification evidence](rfcs/0157-mcp-verification-cohorts.md) for overlapping
requests on a pinned snapshot. Use `stats.coalesced_verification` to identify a
reply that reused an in-flight report.

### Codex

With `graph-mcp` on your shell path, run
`codex mcp add graphc -- "$(command -v graph-mcp)"` once. This records the
absolute path, so rebuilding the same binary needs no new registration.
Use `codex mcp get graphc` to check the command. From the project directory,
run `graph-mcp --show-project`, start a fresh `codex` session and check
[`/mcp`](https://learn.chatgpt.com/docs/extend/mcp?surface=cli) for `graphc`.
Leave the working directory, database and package arguments unset for
[automatic discovery](#project-discovery).

To guide tool choice across sessions, put a short instruction in the
application's [`AGENTS.md`](https://learn.chatgpt.com/docs/agent-configuration/agents-md).

> Use the graphc MCP server for GraphC discovery, graph edits, verification
> and execution. Start with graph.describe and use stdlib.find to look for
> existing capabilities. Keep a draft on the same connection. If the server
> is unavailable, report the problem. Leave native linking and live grants
> to the operator.

To test the connection, ask Codex to call `graph.describe` with
`{"topic":"stdlib"}` using only the graphc MCP server. This works even
in an empty graph. A startup error about a missing `ttlMs` on
`server/discover` means the server needs updated discovery metadata.
Rebuild `graph-mcp`, check the registered path and restart the session.

### Claude Code

With the development build on your path, register the stdio server once:

```sh
claude mcp add --transport stdio --scope user graphc -- "$(command -v graph-mcp)"
```

Then start a new session after rebuilding `graph-mcp`. The server asks
Claude Code to [load two tools up front](https://code.claude.com/docs/en/mcp#mark-a-tool-to-load-upfront-or-stay-deferred)
when the launcher exposes them. `graph.describe` explains GraphC syntax and
provides examples. `graph.search` finds nodes by name or UUID. The other tools
stay available through tool search. The client's loading settings take precedence.

With the server registered as `graphc`, use the ToolSearch query
`select:mcp__graphc__graph_query` to load `graph.query`. If you chose
another server name, use the full name from Claude's deferred tool list.
Keep the original dotted names in data, including `op` inside `graph.batch`.
Use the same MCP connection through edits, verification and execution.
A separate CLI process cannot use its draft handles.

If Claude sees the wrong graph, run `claude mcp get graphc` in the project
and check the active command and arguments. A [local registration can override
the user registration](https://code.claude.com/docs/en/mcp#scope-hierarchy-and-precedence).
An explicit `--db` selects that store even when the working directory changes.

### Project discovery

Register [`graph-mcp` once](../README.md#use-graphc-with-mcp)
and launch the client in a trusted working directory. `graph-mcp --show-project`
prints the selected root, database path, existence flag and optional sources.
Detection uses the server process's working directory when it starts.
Use `--project DIR` to pin one directory if the client starts elsewhere.

The nearest `graphc.app.json`, `graphc.workspace.json`, `.graphc`
directory, recognized store, sources document or Git
root determines the project. Without any marker, the working directory wins.
`.graphc/graph.sqlite` takes priority over a single GraphC `.sqlite`,
`.sqlite3` or `.db` at the root. The launcher checks the GraphC application
identifier. Other SQLite databases are ignored. It refuses to guess between
multiple matches. `--db DB` fixes the store and disables all inference.
`--packages FILE` may be used independently to select a catalog.

For the bundled library, run `graphc init` in the project before starting
the client. This explicitly authorizes installing the bundled packages into
an empty default store with the tested policy. Initialization builds and
verifies them offline, writes `.graphc/sources.json` and pins the selection
in `.graphc/graphc.lock`. A second run checks integrity and keeps the existing
commit. Run `graphc verify .graphc/graph.sqlite --policy tested` for a new
verification request. Restart a running server to pick up source changes.

The server can also create an empty store on first use. Neither discovery
nor initialization grants a session specification editing or live I/O.
Pass `--allow-spec-changes` only to authorized authors. See the
[project discovery RFC](rfcs/0054-project-discovery.md) for boundaries,
legacy filenames and the trust model.

### Transport

For an explicit store, start `graph-mcp --db /absolute/path/to/graph.sqlite --policy tested`. The process
accepts one JSON-RPC message per line. Only protocol messages go to stdout. The
[2026-07-28 discovery protocol](https://modelcontextprotocol.io/specification/2026-07-28/server/discover)
uses per-request metadata. The server also accepts the
[legacy initialize handshake](https://modelcontextprotocol.io/specification/2025-11-25/basic/lifecycle)
for 2025-11-25, 2025-06-18, 2025-03-26 and 2024-11-05 clients.
Use `tools/list` and `tools/call`. Tool results include both structured content and
the equivalent JSON text. A rejected operation, unmet verification policy or merge
conflict sets `isError`. Transport and request errors are JSON-RPC errors.

The server processes calls serially, limits calls to 256 per second and caps structured
tool responses at 1 MiB. Each tool call returns a single response, including when
`graph.execute` processes a stream. The transport has no subscriptions or mid-call
cancellation. Use separate processes for concurrent agents. Each draft handle is a
random UUID valid only within one running process. A process may hold 16 drafts.
EOF drops all uncommitted changes. See [the executable client](../examples/agent.py).

With MCP version 2026-07-28, both `server/discover` and `tools/list` include private
[cache hints](https://modelcontextprotocol.io/specification/2026-07-28/server/utilities/caching).
The full catalog has `ttlMs: 60000`. A `--tools` selection has `ttlMs: 0`.
Fetch graph data through tool calls each time the selected branch or draft may
have changed. Use the same stdio connection throughout a transaction.

### Official Python SDK

The [optional client test](../tests/Integration/sdk_client.py) exercises discovery,
validates inputs against the advertised schemas, repairs a rejected transaction and
checks the result after a process restart. It works with the
[MCP Python SDK](https://github.com/modelcontextprotocol/python-sdk) in an isolated
environment. GraphC and its standard CTest suite do not require this SDK.

```sh
for sdk in 1.30.0 2.3.0; do
  python3 -m venv "build/mcp-$sdk"
  py="build/mcp-$sdk/bin/python"
  "$py" -m pip install "mcp==$sdk"
  "$py" tests/Integration/sdk_client.py build/dev/graph-mcp
done
```

### Choose tools for one session

For an agent that only inspects call relationships, launch a smaller catalog.

```sh
build/dev/graph-mcp --db "$db" --tools graph.search,graph.query,graph.dependencies,graph.dependents
```

Omit `--tools` for the full interface. A selected tool list controls the
catalog, direct calls, nested batch edits and refactoring actions. The launcher can combine it
with `--structured-only`. The modern protocol advertises a private catalog
with zero TTL for this option. Use the same transaction and policy controls
as with a full list. See [requirements for composed operations](rfcs/0038-selected-tools.md).

### Compact results

For a client that consumes `structuredContent`, launch `graph-mcp --db DB --structured-only`.
This optional mode sends the structured object with an empty `content` list. The default
keeps the [recommended text fallback](https://modelcontextprotocol.io/specification/2026-07-28/server/tools).
Connections using versions earlier than 2025-06-18 retain that fallback in either mode.
This choice only changes the transport. Errors and successful results use the same schema.
Use `python3 examples/agent.py --bin build/dev --structured-only --selected-tools`
for the complete editing workflow with 16 tool schemas.

### Reduce tokens during coding

Tool schemas and replies that the client forwards count toward model input.
Tool names and arguments generated by the model count toward model output.
MCP wire counts measure the exchange with GraphC. To measure model usage,
record the provider's input and output totals for the whole coding task.

1. Select the tools needed for the task with `--tools` and use
   `--structured-only` when the client reads `structuredContent`. With a
   deferred catalog, load specialist tools and `graph.describe` topics as needed.
2. Read a projection using `graph.query.fields` or inspect a small subtree
   with `graph.expressions`. Submit a local edit by expression ID with
   `if_revision`. Use batch names for related declarations and
   `summary_only: true` when a batch count and assigned IDs suffice.
3. Keep the draft on one connection. Preview the edit once, then stage by
   `review` using `graph.stage_review`. Keep `graph.verify` at its default
   verbosity and fetch a counterexample, more diagnostics or full evidence
   when it informs the next decision. Keep publication a separate `graph.commit`.

The [wire measurements](../benchmarks/RESULTS.md#compact-coding-loop)
show roughly 78% fewer wire tokens for Demo F with a selected catalog and
compact replies. Staging a named batch by digest cut request tokens by about
60% in the separate 16-function benchmark.

#### Move routine decisions out of the model loop

Use `graph.workflow` with `intent: "repair"`, the open `tx`, the draft's
current snapshot digest as `revision`, and the local function `id`. The
workflow searches within existing contracts for pure, call-free functions
and returns a compact `preview` status with the candidate snapshot and
review digest. `request.expression_id` narrows the search.
`request.attempts`, `candidates`, and `edits` use the existing
`graph.repair` limits.

If the search is unresolved, use the returned `expression_id`, typed
`focus` and `witness` to choose a replacement. Read the witness's `contract`
with `graph.query` when you need the exact precondition or postcondition.
Submit `request` with
`expression_id` and `body` on the same pinned draft. GraphC checks the
replacement under the launch policy before offering a review. To inspect
the proposed edits and evidence, call the workflow with the same draft pin
and `request: {"review":"<digest>"}` in place of `id`. Then use
`graph.stage_review` and `graph.commit` as separate calls. See
[the repair workflow RFC](rfcs/0165-compact-repair-workflow.md).

For a coding host, start with a pinned snapshot, the requested change and
the required checks. Let the host resolve IDs, keep the draft, preview and
stage edits, and run those checks through MCP. Give the model the relevant
typed slice and let it submit a single replacement or select a candidate
to preview. Use a short session-local selector for the pinned expression or
candidate. Reject stale selectors when the underlying view or proposal changes.

Return the changed targets, check status, and an actionable diagnostic or
counterexample. Keep the full diff, evidence and artifacts available to the
model and reviewer. Include unresolved or skipped checks in the status and
label reused evidence separately from fresh execution. For `graphc.app/2`,
include `graph.app_obligations`, `graph.app_test` and the locked build in the
workflow. Keep GraphC's permissions, review, branch-head and commit checks
in effect.

When an existing contract or explicit intent determines the change, try
bounded `graph.repair`, `graph.refactor` or `stdlib.plan` as appropriate.
A mechanical refactor can use `graph.refactor` with `equivalence: true`
and `summary_only: true`, then stage the review by digest. Request the
ordinary preview to inspect the diff before staging.
A deterministic workflow can produce a candidate without invoking a model.
The [repair test](../tests/Integration/repair.py) exercises this for a
reversed comparison, including stale revisions, a search budget, and a
fresh verification. If the operation cannot establish a candidate, return
the witness or missing decision for the model or author to resolve. Any
change to the governing specification needs its own review.

Compare direct MCP, host-managed edits and host-generated candidates on
the same tasks with the same pinned checks. Include local repairs, structural
refactors and tasks that require a new implementation. Report model input,
generated tool arguments, total model output and independently accepted
patches. Include failed attempts, retries and reviewer usage. Separate cold
discovery from resumed sessions and measure host work and latency alongside
token savings.

## Read and write operations

The [scalar operation table](rfcs/0004-executable-semantics.md) and
[local values and iteration](rfcs/0015-local-values-and-folds.md) together with
[structural values](rfcs/0016-structural-values.md) and
[dynamic values and numbers](rfcs/0043-dynamic-values.md) specify
the executable prefix grammar. Query `graph.describe` with `topic: "function"` or `topic: "types"`
to discover it from an agent.

To create related nodes without spelling out UUIDs, use `graph.describe`
with topic `batch`. Try sending its `changes` to `graph.preview`. Inspect
the impact and pass the returned `review` and a transaction handle to
[`graph.stage_review`](rfcs/0035-staging-a-review.md) in the same session.
Use `refs.inc` from the preview to call the new increment function by UUID. [Batch names](rfcs/0034-batch-references.md)
exist only within one request. Supply `refs` again to refer to existing
nodes or to choose reproducible logical IDs.

When `graph.commit` or CLI `graphc apply` returns `ok: false`, inspect both
`results` and `diagnostics`. A well-typed implementation that fails a test can
have no diagnostics. Each failed obligation in `results` names its `subject`,
`obligation`, `kind`, `status` and `details`. Fixed-case tests include the
arguments and, when execution returns a value, `expected` and `actual`; sampled
properties can include a `counterexample`. Large values may be represented by
identities rather than full data. Treat these as repair feedback for the body,
not permission to modify a specification or weaken a gate. For a syntax or
request error inspect the separate `error` and `location` when available.
A rejected commit publishes nothing and keeps the MCP draft open. For a CLI
rejection, correct the changes, preview again and apply with the new review.

For a [shared type](rfcs/0036-shared-layouts.md), request
`graph.describe` with topic `layout`. Its `change` creates a type
definition. Use the returned `reference` in function signatures and
the type slots of `literal`, `vector`, `alloc`, `cast`, `ok` or `error`. Read `resolved_interface`
to see the concrete signature in the current snapshot.

For a [shared typed constant](rfcs/0032-typed-constants.md), request
`graph.describe` with topic `constant`. Stage its `change` with
`graph.batch` and use the returned `read` or `lookup` in function
bodies. `graph.query` with `fields: ["resources"]` returns the type and
value. Use independent literals for predicates and contracts.

### Write a checked sequence

Request `graph.describe` with `{"topic":"flow"}`. Try this function payload
in `graph.preview`. On success it increments the input. On failure it
forwards the boolean error and skips the addition.

```json
{
  "interface": {
    "params": [{"ok":"i64","error":"bool"}],
    "result": {"ok":"i64","error":"bool"}
  },
  "effects": "infer",
  "body": ["block",
    ["try","n",["arg",0]],
    ["return",["ok","bool",["add",["ref","n"],1]]]]
}
```

Use `bind` for a local, `match` to handle every variant, `require` for an
early exit, `using` or `defer` for cleanup and `transaction` to choose
commit or rollback. The [flow grammar](rfcs/0062-structured-flow.md)
defines evaluation order and the limits of cleanup. Inspect `inferred` in
the preview before staging. Declare direct external interfaces and grant
them separately at launch. Query and patch the canonical expanded body.

### Match an algebraic value

Request `graph.describe` with `{"topic":"types"}`. The `variant` example
gives a recursive tree type, a value, a constructor and a match.
Use its type for parameter zero and `i64` for the result of this body.

```json
["match",["arg",0],{"variant":"node"},{
  "leaf":["payload","node","n"],
  "pair":["add",["call","$sum",["payload","node","left"]],
                ["call","$sum",["payload","node","right"]]]
}]
```

Name the function `$sum` in the same graph batch. Each arm sees only
its case's named fields. A new case invalidates a match that omits it.
Choose a node capacity that fits [the inline layout](rfcs/0082-variants.md).

### Prove structural recursion

Use `["node_count", ["arg", 0]]` to measure a recursive variant.
A pure recursive counter that returns 1 for a leaf and 1 plus the counts
of its two children can have `ensures` equal to
`["eq", ["result"], ["node_count", ["arg", 0]]]`. Omit self-assumptions.
Check `details.induction` and `depth_bound` with `graph.verify` in verbose
mode. If descent or precondition coverage fails, inspect the abstract
checkpoint before attempting replay. See [RFC 0109](rfcs/0109-structural-induction.md).

### Pass a function

Request `graph.describe` with `{"topic":"callbacks"}` for a runnable
`map` payload. To transform a vector in parameter 1 using a closure
in parameter 0, give the closure type
`{"variant":{"shift":{"offset":"i64"},"negate":{}}}` and this body.

```json
["map",["callback",["arg",0],{
  "shift":["$add","offset"],"negate":["$neg"]
}],["arg",1]]
```

Supply the binary and unary functions in the batch. A caller can pass
`{"shift":{"offset":5}}` or construct the closure with `variant`.
For a fixed function use its UUID, `["partial","$add",5]` or
`["lambda",["x"],["add",["ref","x"],5]]`. The [higher-order forms](rfcs/0084-callbacks.md)
also include `apply`, `reduce`, `reduce_each`, `filter` and `map_into`.

Structured forms also work [inside an ordinary expression](rfcs/0105-nested-forms.md).
For example, use `["if", ["arg",0], ["map","$negate",["arg",1]], ["arg",1]]`
to map only on the true branch. An omitted effect declaration is inferred
for this whole body. Inspect the inferred effects of both branches.

### Instantiate a semantic template

Use `graph.describe` with `{"topic":"generics"}`. Create its operation and a
binary integer addition function. Pass the operation ID to `graph.instantiate`
with `bindings` like `{"N":3,"T":"i64","E":[],"F":"<addition UUID>"}`.
Check `status` and `laws` before previewing the returned changes. The example
reduces an array and a seed. Try subtraction to get a counterexample.
Pass the manifest ID to `graph.explain` to inspect its evidence dependencies.
[Semantic templates](rfcs/0085-semantic-templates.md) support qualified
ownership, dimensions, precision, effect bounds and callback laws.

For reductions over records, arrays or variants, inspect `laws[].closure`
as well as the callback revision. The [law check](rfcs/0107-compound-laws.md)
includes transitive pure helper bodies. A counterexample to commutativity
can be replayed by executing both argument orders.

### Differentiate a numerical function

Use `graph.differentiate` with a function ID to request a scalar loss
gradient. For example, the payload in `graph.describe` topic
`differentiation` multiplies two doubles. Preview and stage the returned
changes, commit, and execute `entry` with `[4.0,7.0]` for
`{"value":28.0,"d0":7.0,"d1":4.0}`. For one coordinate use
`request: {"mode":"partial","coordinate":0}`. Use `{"mode":"jvp"}`
for directional derivatives. See [differentiation semantics](rfcs/0086-forward-differentiation.md)
for tangent precision, branches and invalidation.

For a scalar loss use `request: {"mode":"reverse"}` to compute all
partials in one backward sweep. For vector output, use `{"mode":"vjp"}`
and append a seed of the output shape to the entry arguments.
For example, the product of two doubles with arguments `[4.0,7.0,2.0]`
returns `{"value":28.0,"d0":14.0,"d1":8.0}` in VJP mode.
See [reverse differentiation](rfcs/0099-reverse-ad.md) for limits and
precision.

To keep the same callable entry across edits, include `"stable":true`
in the first request. Repeat it with `tx` after editing the source, preview
and stage all affected derivatives in that draft, then commit. A running
instance keeps its prior code until reload. See
[refreshing derivatives](rfcs/0100-stable-derivatives.md).

### Run a GPU kernel

Use `graph.describe` topic `gpu` to get an example function and inputs.
Call `graph.compile` with `emit` set to `gpu_mlir`, `metal` or `wgsl`.
On macOS run `graph.execute` with `device: "metal_checked"` and
`inputs: [[6,7],[-3,4]]`. Check the returned accelerator observation for
device, kernel digest and CPU comparison. Use `metal` to omit the integer
comparison. Floating kernels always require CPU agreement.
The [GPU kernel ABI](rfcs/0087-gpu-kernels.md) documents WebGPU buffers
and the supported pure subset.

For arrays, records and gradients inspect `layout` in the compile reply.
Pack consecutive rows per argument, with the result in the last buffer.
Use `input_words` and `output_words` as strides and compare all floating
results with the CPU. The [GPU product layout](rfcs/0101-gpu-products.md)
also covers static folds and indexing.

### Run a GraphC application in the browser

Configure with `wasm-ld` on PATH. Use `graph.app_obligations` and
`graph.app_test` in the project, then `graph.app_preview` with
`wasm: true`. Pass its review to `graph.app_build` as `if_review` with
`wasm: true`. Serve the returned `browser` directory on localhost or
over HTTPS. Import `loadGraphC` from `./graphc.mjs`, await it and call
the returned function with an argument array. Use the included page
for interactive inputs. The CLI equivalent for a locked project is
`graphc build --locked --wasm`. For a database use
`graphc build DB --root UUID --wasm NEW_DIR`. For inline bytes use
`graph.compile` with `emit: "wasm"`. See [browser ABI](rfcs/0088-browser.md).

### Check WebGPU against WebAssembly

For a pure GPU row kernel use [`webgpu: true`](rfcs/0104-browser-gpu.md)
on both `graph.app_preview` and `graph.app_build`. Use the same review.
The CLI equivalent is `graphc build --locked --webgpu` or
`graphc build DB --root UUID --webgpu NEW_DIR`. For an inline module use
`graph.compile` with `emit: "webgpu"`. In the served directory, run

```js
import {loadGraphCGPU} from "./graphc.mjs"
const run = await loadGraphCGPU()
const {results, accelerator} = await run([[6, 7], [-3, 4]])
```

The example arguments match the `gpu` topic's multiply kernel. Each
batch needs a WebGPU adapter. The browser checks all output words against
WebAssembly and rejects a mismatch. Use a worker with a deadline as in
the included page.

### Select or specialize from an observed workload

Use `graph.describe` topic `pgo` for example inputs. Call `graph.profile`
with `id`, `inputs` and optional `request` fields such as `argument`,
`candidates` (function IDs), `minimum_percent` and `repetitions`. Inspect
`excluded` before passing the returned `profile` and `digest` inside
`graph.optimize`'s request for the same `id`. Its default latency
objective needs a five percent median improvement. Use `objective:
"hot_path"` for a guarded specialization without a timing requirement.
Preview and stage the changes to pin the choice. Profiles can contain
hot input literals. See [profiling and proof boundaries](rfcs/0089-profile-guided-optimization.md).

### Update a running application

Use `graph.describe` topic `live` for a counter. Once committed, pass
its function ID and initial `state` to `graph.live_start`. Copy the
returned `instance`, `generation` and `sequence` into `graph.live_step`
with `event`. Commit a new body and use `graph.reload` with the most
recent counters and `preview: true`. Apply its `review` as `if_review`
with the counters from `active`. Use `graph.live_status` to resynchronize
and `graph.live_stop` to release the instance.

To follow a branch in a running process, use
`graphc live DB --root UUID --state 0 --follow` and send one line at a
time, for example `{"event":42}`, `{"status":true}` or `{"reload":{}}`.
See [hot reload](rfcs/0090-live.md) for pure migrations and failure behavior.

### Find gaps in a test suite

GraphC includes a bounded `mutation_testing` report by default after successful
verification, graph commits, and native application test and publication checks.
It checks changed functions or the function selected by `graph.verify`.
Regression suggestions are advisory. Pass `--no-mutation-testing` to the CLI or
MCP launcher to disable automatic checks, or use `mutation_testing: false` on
an MCP verification or commit request.

Call `graph.mutation_test` with a local pure function `id`. GraphC checks the
tests attached to that function and its transitive callers, then reruns them
on bounded, single-expression mutations. Use `tx`, `snapshot` or `branch` to
select the view. `request.path` or `request.expression_id` focuses the search.
Use the returned `next_offset` as `request.offset` to continue a scan.

Set `request.generate` to return a batch of regression tests. Each proposed
test has a generated input and an expected result from the original function.
GraphC checks that it passes on the original and fails on a surviving mutation
in the test worker. Review the expected result against the intended behavior.
Pass the returned `changes` to `graph.preview`, or call `graph.mutation_test`
with `stage: true` and a `tx` to generate and stage the tests in one call.
Verify and commit the draft through the usual workflow.

The CLI accepts the same request. Set `FUNCTION_ID` to the function UUID.

```sh
graphc call program.sqlite graph.mutation_test \
  --args "{\"id\":\"$FUNCTION_ID\",\"request\":{\"generate\":true}}"
```

See [mutation testing](rfcs/0153-mutation-testing.md) for status meanings,
search limits and the optional comparison domain.

### Challenge a specification

Call `graph.adequacy` on a contract ID or on a function ID with
`request: {"requires":true,"ensures":["ge",["result"],0]}`.
Include an optional `intent` postcondition to look for an admitted violation.
Set `influence:true` to test for ignored arguments and a constant implementation.
Inspect `checks` for witnesses and unresolved probes. Use `graph.verify`
separately to check the body. See [RFC 0091](rfcs/0091-adequacy.md).

In the [adequacy example](../tests/Integration/adequacy.py), a pure
`(i64, i64) -> i64` function that always returns `0` passes `graph.verify`
with `requires: true` and `ensures: true`. The contract is total because
every input admits some result. Suppose the function should return its
first argument. On `[7,2]` the constant body returns `0` when you expect `7`.

Challenge the contract ID with
`request: {"intent":["eq",["result"],["arg",0]],"influence":true}`.
`graph.adequacy` reports `violates_intent` and shows `0` in
`checks.constant_possible.witness.result`. The solver's example in
`checks.implies_intent.counterexample` pairs inputs with a result the
contract permits despite violating the intent. This pair can differ
from the execution above.

### Discover inductive or intermediate facts

Use `graph.discover_invariants` with a function or contract ID. For a function,
provide optional `request.requires` and `request.ensures`. Use a closed
`site` from `graph.expressions` to investigate an intermediate result.
Supply optional typed `hints` and a probe `limit` up to 32. For an outer
loop, `["local",0]` denotes the accumulator and `["local",1]` the completed
iteration count as an i64. Inferred recurrences preserve integer widths,
including different widths in one record. Inspect `facts` and
`established`. Preview the returned
`changes` or copy the checkpoint into a draft claim and run `graph.verify`.
See [RFC 0092](rfcs/0092-invariants.md).

### Validate the lowering

Use `graph.validate_translation` with a function ID to compare its typed
semantics with its target's LLVM entry and callees. Use the same optional
`triple` as `graph.compile` and `graph.explain`. Set `request.candidate`
to a replacement UUID or `request.requires` to a typed input restriction.
On disagreement inspect the canonical arguments, source and lowered
observations. Inspect `modules` for the precise IR artifacts. This checks
the IR boundary. See [RFC 0093](rfcs/0093-translation.md).

### Require a reviewed CPU object

Use `graph.validate_translation` with `request:{"stage":"backend"}`
to compare an inline function to its LLVM IR and emitted native objects.
Use `stage:"object"` for only the downstream question. Inspect
`checks`, `failed_stage`, `modules`, `machine_code_checked` and `boundary`.
A reusable `proven` answer covers the stated input domain and the
selected artifacts. Treat an unresolved input as a request for further
analysis. An example [policy](rfcs/0127-object-validation.md) rule is
`{"op":"graph.validate_translation","id":"<function UUID>","request":{"stage":"backend"}}`.
Inspect `checked_units`, `object_set` and `restricted_domain` in the
verbose verification results.

### Check byte operations in a CPU translation

Use the CPU stages with `input` or `output` effects. A successful
comparison checks reported length and every captured byte as well as
the returned value. Inspect `output_length` or `output_byte` differences
in the counterexample. An unresolved address bound cannot authorize
publication. See [RFC 0134](rfcs/0134-byte-validation.md).

### Check adapter calls after compilation

Use CPU translation validation for inline external calls. Check
`external_sites`, `external_model` and `provider_checked`. On an
`external_call` mismatch inspect `counterexample.call_index` and
`lowered_call`, then replay the source transcript using `graph.execute`.
An adapter still needs its own conformance evidence and permission.
See [RFC 0135](rfcs/0135-call-validation.md).

### Validate storage in a CPU program

Use `request.stage:"backend"` with the original function ID. Inspect
`memory_commands`, `memory_model`, `runtime_checked` and, for buffered
calls, `provider_checked`. The proof checks the commands issued to the
worker and the code that handles their replies. Use `graph.verify_behavior`
for bounds, contents and ownership claims. A possible abstract mismatch
stays unresolved. See [RFC 0136](rfcs/0136-storage-validation.md).

### Validate scheduled tasks

Request the CPU `backend` stage on the original task group. Inspect
`task_group.schedule` and `wrappers` for the channel plan and the
per-target evidence. A `task_counterexample` supplies inputs to the
identified task. The scheduler and its timing still require separate
checks. See [RFC 0137](rfcs/0137-task-validation.md).

### Audit an entire CPU program

Use `graph.validate_translation` with `request:{"stage":"program"}`.
Check `coverage`, `gaps` and the paged `items`, ordered with unresolved
entries first. Request `verbose:true` for the complete object list on
success. Follow any failed item with the `backend` stage on that ID.
An operator can require the `program` stage through the ordinary analysis
policy. See [RFC 0138](rfcs/0138-program-validation.md).

### Check runtime-sized loops

For an original CPU entry containing one `each` or large `fold`, run
`graph.validate_translation` and inspect `induction`. It reports the kind,
state width and declared bound. [RFC 0139](rfcs/0139-loop-translation.md)
checks initialization, an arbitrary step and termination through LLVM IR.
An unproved arbitrary step may need a stronger invariant. Only a proven
stage satisfies policy.

[RFC 0140](rfcs/0140-machine-induction.md) extends the same check to
`stage: "backend"` and to one traversal inside a larger expression.
Inspect `induction.rotated` when the target skips the body on empty
input. Layout inference is separate from checking every carried value
in the compiled object.

### Inspect unresolved loop proofs

For `graph.validate_translation`, use the reported `obligation` to distinguish
control and initiation, preservation, the returned result, the output cursor
and emitted bytes. `update` and `lane` are zero-based. A partial set of
successful paths never satisfies the publication gate. See
[RFC 0141](rfcs/0141-loop-obligations.md).

### Check linked WebAssembly

Call `graph.validate_translation` with `request:{"stage":"wasm"}`
and a pure inline entry. Inspect `linked_module_checked`, `linked_module`,
`bridge` and `modules`. Use `graph.explain` with `query:"wasm_link"`
to inspect link dependencies. With a matching operator translation rule
a browser build must reproduce the validated bytes for the entry, or
for each kernel in a tensor bundle. See [RFC 0128](rfcs/0128-linked-wasm.md).

### Check GPU code

Use `graph.validate_translation` with `request:{"stage":"webgpu"}`
for a checked WebGPU bundle or `metal_checked` for Metal execution.
Inspect `reference`, `gpu_mlir`, `kernel`, `numeric_semantics` and any
`failed_stage`. For raw code use `gpu_mlir`, `metal` or `wgsl`. An
overflowing input can disprove an unguarded kernel while the guarded
path remains valid. Under a translation policy include a matching rule
for every kernel. Keep the per-row reference checks enabled. Device
compiler and hardware behavior remain assumptions. See
[RFC 0129](rfcs/0129-device-validation.md).

### Share analysis evidence across workers

The CLI operator can verify under a policy and use
`graphc cache export DB DIR --sign KEY --policy-file POLICY`
on the same snapshot. A receiver can use
`graphc cache import DB DIR MANIFEST --trust WORKER --expect-snapshot DIGEST`.
The worker pin comes from the operator. Run verification locally under
the intended policy. Inspect query reuse and executions separately.
The MCP server cannot sign batches or grant trust. See
[RFC 0130](rfcs/0130-analysis-exchange.md).

### Review a release

Use `graph.release_plan` on a committed function to review the selected
native closure, evidence and operator policy. The release identifies
the full graph, including metadata. Keep `review`, `entry`, `artifact`
and `evidence` together. An operator can then use `graphc release pack`
with `--if-review`. On receipt `graphc release verify` checks the pinned
program and signed evidence under local policy. Add `--audit` for a
fresh comparison before ingesting the batch. See
[RFC 0131](rfcs/0131-release-bundles.md).

### Roll out an approved release

Use `graphc deploy` with an operator-provided fleet file. Stage a signed
release at each member, return their readiness receipts, commit the
required quorum and activate one generation at a time. Pin the active
decision on every invocation. Use `status` for the local generation
and `recover` to re-export a committed decision after interruption.
The transfer directory can be disconnected after activation.
See [RFC 0132](rfcs/0132-deployment.md) for role separation and commands.

### Keep replicas online through activation

Start `graphc deploy serve` with the current decision and an explicit
loopback listener. Each client sends a JSON line with the desired
decision, arguments and optional input. On `conflict`, check whether
another member is still serving that decision. A new generation can be
activated without dropping existing connections.
See [RFC 0133](rfcs/0133-replica-listener.md).

### Check event sequences

Use `graph.verify_temporal` on a pure reducer or live step with `request.initial`.
Add state predicates `invariant`, `eventually`, `recurrently`, or a `response`
with `when` and `then`. An explicit `events` list restricts the model.
`fair_events` requires each named event to recur infinitely often.
Replay the returned `events` with `graph.live_step` for live signatures, repeating
the suffix at `repeat_from`. Use `method:"induction"` for safety over all
events without enumerating them. See [RFC 0094](rfcs/0094-temporal.md).

### Trace classifications through packages

Use `graph.describe` with `topic:"information_flow"` for a classified export
example. Place `classification` beside `target` in a workspace export. Call
`graph.information_flow` on a function ID with optional obligation fields
in `request`. Inspect the result labels, source pins and trusted native
clears. For applications run `graph.app_obligations`, `graph.app_test` and
the locked build. See [RFC 0095](rfcs/0095-information-flow.md).

### Check crash consistency

Use `graph.describe(topic="crash_consistency")` for the typed storage action.
Call `graph.verify_crash_consistency` on a pure writer with request fields
`initial`, `observe`, `specification` and optionally `recover`, `requests`,
`atomic_bytes` and `repeat`. Use `repeat: true` for arbitrary sequences from
the requested alphabet. Read the actual alphabet and atomic unit alongside
the verdict. On a failure replay the trace's requests and surviving disks
through the writer and recovery functions. See
[RFC 0096](rfcs/0096-crash-consistency.md) and
[the journal test](../tests/Integration/crash_consistency.py).

### Check repeated and reordered delivery

Call `graph.verify_distributed` on a pure receiver with request fields
`initial`, `messages` and `specification`. Supply `observe` to abstract
private receiver state and `peers` for additional replicas. Choose
`ordered`, `unordered` or `convergent` consistency and set `window`,
`attempts`, `copies` and `max_losses` for the intended transport.
Inspect `completed_states` and `exhausted_states` separately. Replay
`deliver` actions with their original message index, including late
copies after acknowledgment. See [RFC 0097](rfcs/0097-distributed.md)
and [the distributed test](../tests/Integration/distributed.py).

### Export and check an executable proof

Use `graph.certificate` on a contract id. The default derives a summary.
Use `request.mode = "pin"` to obtain the exact theorem digest from a reviewed
snapshot without solving. Use `mode = "export"` for small proofs. Supply
`request.certificate` to `graph.check_certificate` to check against that
snapshot. For any size, export with `graphc certificate DB CONTRACT NEW_FILE`.
On another machine run `graph-proof FILE --expect THEOREM_DIGEST` using
the digest from the consumer's trusted snapshot. No graph database or
solver search is needed for the latter. See
[RFC 0098](rfcs/0098-certificates.md) for proof scope and limits.

[Bounded tree proofs](rfcs/0106-tree-certificates.md) can establish properties
of constructors, projections and exhaustive matches over every canonical
input of a recursive variant. Small structurally recursive functions can also
be certified by unfolding the executable bodies.
Use the CLI to transport large proofs. `unknown` or `unsupported` issues
no proof.

### Require a reviewed analysis before publication

Launch with `--policy-file FILE` using [graphc.policy/2](rfcs/0102-analysis-policy.md).
Use `graph.requirements` to page through the reviewed analyses and
`graph.verify` without `id` to enforce them on a draft. Inspect
`analysis_checks`, verbose results and diagnostics. A failed rule blocks
a commit, build or live update. Run its `op`, `id` and `request` directly
on that view to investigate. In a storage or delivery rule, obtain
`references` from the reviewed specification and observer closure digests.
Pin critical contract revisions independently. The [completion example](../examples/completion.py)
builds such a policy and uses it across an implementation change.

### Check implementation eligibility in an analysis

Inspect [`resolutions`](rfcs/0103-analysis-resolutions.md) for the source
and any executable inputs to an analysis. An implementation pin can expire
while the body still has a valid proof. Resolve that dependency before
using the program. A cached proof or a detached certificate cannot refresh
the selection.

### Require behavior across calls

Use `graph.describe` with topic `behavior`. Ask `graph.verify_behavior`
about a function before making a claim mandatory. For example, place the
following map under `obligations.behavior` in a checked application that
uses a Boolean commit adapter.

```json
{
  "commitBeforeAck": {
    "request": {
      "ensures": ["if", ["eq", ["result"], 303],
                  ["call_result", "store.commit", 0], true],
      "covers": ["eq", ["result"], 303]
    }
  }
}
```

With no `id` the claim covers the entry. Set `id` to a reachable UUID or
local alias for a component. Inspect `semantic_obligations.behavior`
for scope, path and evidence. Use `graph.app_obligations`, `graph.app_test`
and a locked build. A counterexample may include a replay for
`graph.execute` in the worker. The model allows arbitrary typed
host replies. Exercise a concrete host separately to check its behavior.
See [RFC 0108](rfcs/0108-application-behavior.md).

### Prove storage-sensitive behavior

For a byte-copy operation from a view to a new owner of length `n`, require
`["ge",["memory_limit"],["add",96,["mul",2,["length",["arg",0]]]]]`.
This allows two descriptors and two payloads. In `ensures`, compare
`["at",["result"],["proof_index"]]` to the original argument under an
in-range guard. Use `memory_peak` for temporary reservations and
`memory_used` for retained storage. A `fresh_arena` proof includes import.
Expand closed storage helpers via `arena_calls` or query the whole
supported call closure with `graph.verify_behavior`. See [RFC 0110](rfcs/0110-storage-proofs.md).

### Check concurrent transactions

Ask `graph.verify_transactions` about a pure handler and a finite workload.
For example, use `{"initial":0,"requests":[1,2],"isolation":"optimistic","max_faults":1}`
to explore two writers, conflicts and lost acknowledgments. Equal values
at two positions represent distinct requests. Group sequential operations
with `clients`. Inspect `complete`, `retry_commits`, `conflicts` and
`counterexample.trace`. A `retry` predicate can allow a conflict reply
but a second state change is always a failure. Use a separate typed
`specification` to check the sequential semantics. A reviewed policy
must pin its closure via `references.specification`.
See [RFC 0111](rfcs/0111-transactions.md) for the atomic commit assumption.

### Inspect and check native adapters

Use `graph.adapter_plan` on a replay test. Inspect its returned `test`
pin, `entry`, `grants` and `calls`. The operator can supply the probe
document to `graphc build DB --root ENTRY --native LINKS --exe NEW --probe FILE`.
This runs real effects on the selected fixture. Supply approved observations
to a later build through `--adapter-policy` or to the MCP launcher via
`--app-adapter-policy` with `--app-native`. Inspect `adapter_trust`
for uncovered operations and outstanding assumptions. These checks cover
only the observed fixture. See [RFC 0112](rfcs/0112-adapter-conformance.md).

### Audit the contracts used by a program

```json
{"op":"stdlib.coverage","args":{"request":{"root":"<entry-uuid>","gap":"proof"},"limit":10}}
```

Read `counts` before looking at individual gaps. Each package includes
its version and digest. A missing proof can mean an absent contract,
invalidated evidence or an unresolved or refuted obligation. Use
`request.verify` to recheck selected contracts without running tests.
Use `gap` values `tests`, `external`, `contract` or `index` to inspect other
gaps. A proof concerns only the declared property and its preconditions.
See [RFC 0113](rfcs/0113-proof-coverage.md).

### Compose a hierarchy

Use `stdlib.compose` with `request.goals` mapping labels to typed
requests. Each subgoal needs a result guarantee and a unit example.
In a parent schedule use `{"goal":"normalize","args":[["arg",0]]}`.
For a pure i64 or Boolean computation, supply `params`, `output`, an
equality of the result to a binary expression, a root `test` and
`partition:2` to derive subgoals. Inspect `subplans` and `obligations`
before staging the single proposed batch. Replay the root resolution
to recheck its complete dependency graph.
See [RFC 0114](rfcs/0114-hierarchical-composition.md).

### Repair a disproven contract

Call `graph.repair` with a local function `id`, optionally `tx` and
`request: {"path":"/1","edits":1,"candidates":96,"attempts":12}`.
An `expression_id` can replace `path`. Inspect `witnesses`, `search` and,
if blocked, `policy_rejection`. Only `verified` offers a revision-guarded edit.
Preview its `changes` with `graph.preview` using the same `tx`, inspect the
returned diff and review, then use `graph.stage_review` with `tx` and `review`
in the same session (or replay `graph.batch` with `if_review`). Call
`graph.commit` separately.
See [RFC 0115](rfcs/0115-counterexample-guided-repair.md).

If the search runs out of budget, inspect the witnesses before retrying.
In the [repair examples](../tests/Integration/repair.py), a reversed
comparison with `request: {"path":"/1","attempts":1}` returns
`status: "unresolved"`, `search.limit_reached: true`, two witnesses and
`changes: []`. A separate case has the right comparison but returns
`2` and `10` where the contract requires `5` and `7`. Searching without a
path at the default attempt limit with `request: {"edits":2,"candidates":256}`
returns exactly two edits in `changes[0].args.edits`. Here
`search.refuted_by_witness` counts over 50 rejected candidates. Count
`witnesses` separately. Verification gives no guarantee of a globally
minimal repair.

### Infer a contract or extract a shared function

Use `graph.synthesize_spec` with a local function ID and optional
`request.intent` for an independent constraint on its behavior. Pass the
`subjects` of a repeated pattern from `stdlib.find_missing_capabilities` to
`graph.generalize` in its request. Review `bindings`, `equivalences`,
`ensures` and `evidence`. Default proposals add a helper, tests and a
contract. Set `replace` for caller edits. Use `bind_contracts` only when
reviewing changes to formal proof dependencies with specification authority.
See [RFC 0116](rfcs/0116-specification-synthesis.md).

### Plan a verified program

Send `stdlib.plan` a composition request. For example, combine
`params: ["i64","i64"]`, `output: "i64"`, `effects: []`,
`ensures: ["eq",["result"],["add",["mul",["arg",0],["arg",1]],1]]`
and `test: {"args":[3,4],"expected":13}`. Inspect `planning.rounds`
and `planning.generated`. Set `construction.max_generated` to zero for
reuse only. Preview the combined batch before committing. Save its
`resolution` for replay. See [RFC 0117](rfcs/0117-proof-guided-planning.md).

### Revisit an optimization

Call `graph.tune` on a pure function. Use
`request.windows` with two to four batches of argument rows and
`request.measure` for `graph.profile` options. Use `objective` of
`latency` or `hot_path`. Save `profiles` to replay without timing.
Review the returned changes, including any inherited fixtures. On later
cycles pin the last adopted manifest `revision` in `request.if_revision`.
For a checked return to baseline, send that pin and `rollback: true`.
A `hold` makes no change. See [RFC 0118](rfcs/0118-continuous-optimization.md).

### Run asynchronous tasks

Use `graph.describe` with `topic: "async"` for a complete task tree.
Commit its changes, call `graph.async_start` with the tree ID and state
41, then `graph.async_poll` with the returned instance and sequence and
`wait_ms: 1000`. Keep the latest sequence and drain until terminal with no
available events. Expect result 42. Finish with `graph.async_close`.
Use `graph.async_send` for root mailbox input. See [RFC 0119](rfcs/0119-async-runtime.md)
for deadlines, cancellation, backpressure and the interactive CLI.

### Review a package refinement

Inspect `compatibility.added_guarantees` separately from affected bodies
in an upgrade preview. A new proof carries its own preconditions. Existing
imports still pin full descriptors. See [RFC 0120](rfcs/0120-export-refinement.md).

### Recover event state

Launch with `--live-store DB` for one trusted application's private journal.
Set `checkpoint` on `graph.live_start` and supply a unique `request_id` per
step. Reopen with `graph.live_resume`. Compare the original event using
`graph.live_receipt` or retry it unchanged. The outer counters are current,
the receipt counters belong to the successful step. Use `graph.live_history`
for restart and upgrade metadata. [RFC 0121](rfcs/0121-durable-live-state.md)
describes the trust boundary and explicit rebind.

### Keep clients connected through a reload

An operator can add `--listen 127.0.0.1:0` to `graphc live`. Clients submit
typed events over local JSON lines. Use stdin to pause, preview, activate
the reviewed generation and resume. See [RFC 0122](rfcs/0122-live-listener.md)
for grant scope, request IDs, limits and graceful drain.

### Read grid failures

A tensor kernel can run up to 8192 scalar rows in one worker launch. Ordinary
`graph.execute` function batches retain their 256-case limit. Inspect the
guard index and callee location as described by [RFC 0123](rfcs/0123-scalar-grids.md).

### Run a tensor program

Call `graph.describe` with `topic: "tensor"`. Preview, review and commit the
returned changes with specification-edit permission. Use the resulting
`dense` id and example `shapes` with `graph.tensor_plan`. Inspect the step
counts and device choices. Call `graph.execute` with that id, example
`args`, the same device preference and the returned plan as `if_plan`.
Expect `[5, 7, 11, 13]` in the first result's flat `values`.

Use `device: "auto"` or `devices: ["metal_checked", "cpu"]` for an eligible
Apple GPU. Shaped arguments have `shape`, flat row-major `values` and an
optional matching `type`. A changed shape or implementation needs a fresh
plan. Inspect cached dependencies with `graph.explain` and
`request: {"shapes": [[2,3], [3,2], [2]]}`.
See [tensor semantics and limits](rfcs/0124-tensor-programs.md).

### Build a browser tensor application

Use the tensor example's id and shapes with `graph.compile` and
`emit: "webgpu"` or `"wasm"`. Keep `manifest.bundle` for the reviewed
artifact. For a directory use
`graphc build DB --root UUID --shapes '[[2,3],[3,2],[2]]' --webgpu NEW_DIR`.
Serve locally, enter the same argument array and run the program.
WebGPU compares every lane with the linked WebAssembly reference.
See [browser tensor bundles](rfcs/0125-browser-tensors.md).

### Inspect a failed callback law

A generic instantiation can return a guard counterexample on its first
application. For a binary law, replay the first two witness arguments on
the indicated callback. An unresolved law still prevents selection.
See [initial guard checks](rfcs/0126-first-application.md).

### Check application obligations

Create a checked project with `graphc init --template command --checked`
or `graphc init --template service --checked`. The MCP equivalent uses
`graph.app_init` with `checked: true`. For an existing application, keep its
entry and imports, change the descriptor format to `graphc.app/2` and add
the following `obligations` value to `graphc.app.json`.

```json
{"format":"graphc.obligations/1","operations":{}}
```

Run `graphc obligations` or `graph.app_obligations` in the project. This detached check reports
the first violation and outstanding tickets, including the required
finish actions. At an inconsistent join, group `outstanding` by `branch`.
Never sum the `then` and `else` counts. The paths are mutually exclusive
and can share a ticket. Follow `waiting_for` before attempting a discharge.
A pending `transition` requires a branch on its outcome.

In the [stale test example](../tests/Integration/obligations.py), the
[failed test evidence](#read-and-write-operations) in `results` shows
`details.expected: 2` and `details.actual: 1`. The same report gives
`diagnostic.error: "obligation_join"` because one branch drops a Result.
Inspect `outstanding` and the verification counters in `stats`. Both `ok`
and `written` remain `false`. Structural errors stop semantic inspection.
See [RFC 0076](rfcs/0076-obligation-diagnostics.md).

On success check `semantic_obligations.enabled`,
`peak_live`, `reserved_ms` and `max_calls`. Use `graph.app_test` and
`graph.app_build` for the full verification and native-link gates.

Inspect `stats.obligation_summary_executions` and
`stats.obligation_summary_reused` for [per-function analysis](rfcs/0080-obligation-summaries.md).
A cache hit still charges the caller for time, calls and live resources.
Use `graphc obligations --no-cache` to compare with a direct walk.
The optional `stats.obligation_walks` also counts diagnostic replays.

The default application analysis budget is 100,000 expanded expressions.
For a larger application set `obligations.analysis_visits` explicitly
(up to 250,000), review the policy and inspect
`semantic_obligations.analysis_visits` on success. A summary hit consumes
the same budget as a direct traversal. See [RFC 0148](rfcs/0148-obligation-visit-budgets.md).

- Branch on fallible statuses. Handle Result with `try` or `match`, or
  return it. In `each` over a collection of Results, handle the element
  and the accumulator independently. For deliberate exceptions use
  `["ignore_result",expr,"specific reason"]`.
- Pair every start with a finish. Join or cancel and join each task before
  using its parent. Bound live work and give every external call a timeout
  when declaring a deadline.
- Handle both protocol outcomes. Resolve transactions before sending
  irreversible effects. Reuse a single bound idempotency key across retries.
- Mark numeric units and classifications at the entry and external
  boundaries. Treat explicit label removal as a trusted transformation.
  Avoid storing sensitive data in tests, logs or replay fixtures.

The [policy reference](rfcs/0072-application-obligations.md) covers
declarations, package pinning, native deadlines and analysis limits.
Existing `graphc.app/1` projects keep their original behavior.

An installed package may predate operation policies. For a checked
application, the operator can independently approve its additional rules
with `graphc.adapters/2`. Inspect the contracts, then pin the reviewed
`semantic_obligations.policy` digest as `policy` alongside the adapter
approvals. A checked link records the entry and full policy so snapshot
builds repeat the checks. Existing package pins cannot be overridden.
See [checked package links](rfcs/0074-checked-package-links.md) for
bounded writes to a borrowed stream or statement.

### Handle close failures

Pass a failure expression after the cleanup in `using` or after discard in
`lease`. A false result consumes the handle and selects that arm. Omitting
the arm makes a failed close trap. An adapter with the
[release hook](rfcs/0142-fallible-release.md) can report this failure without
transferring a descriptor back to the pool.

### Call checked native wrappers

Use a package's GraphC function. A [checked binding](rfcs/0143-inline-native-wrappers.md)
pins the single function allowed to issue each raw operation. The compiler
inlines the wrapper and keeps its original source sites, grants and cleanup.
Inspect `graph.describe` with topic `native` for the declaration fields.
A wrapper or a transport callback still depends on the reviewed provider.
Inspect the adapter trust report before allowing live calls.

In a cleanup failure arm use `["outcome"]` to inspect the saved return
value. Handle the operation and its close even if both fail. For a saved
owner, move it once to forward its error or drop it before replacing it.
An arm that never refers to the owner releases it automatically.

### Handle fallible GraphC calls

Inspect `failure` in semantic discovery. For a Result use `try` to
propagate or `match` to handle both arms. A fallible Boolean requires
a decision on true or false. A tagged record requires a zero check
on its named `status` or `error` field before accessing the payload.
Bind the call once. A check on another invocation does not apply.
See [required handling](rfcs/0145-required-failure-handling.md) and
[checked standard releases](rfcs/0144-checked-standard-library.md).

Use the optional rollback failure arm when a transaction can fail to
roll back. For example, a handler returning HTTP codes can select
`["transaction", beginOK, commitOK, rollbackOK, 503, ["eq", ["outcome"], 303], 503]`
where each operation is a Boolean expression. A 303 is possible only
on the successful commit path.

### Manage native resources

Check the operation's `ownership` and [protocol](rfcs/0068-resource-lifetimes.md).
Use the provider's actual operation names in place of these examples.

```json
["block",
  ["using","file",["external","file.open"],["external","file.close",["ref","file"]]],
  ["return",["external","file.read",["ref","file"]]]]
```

A borrow uses a live ticket. An alias expires when that ticket closes.
For shared ownership, bind each explicit retain with its own `using`.
Never destructure handles or keep them in service state. Helpers can take
or return a ticket within one invocation. Every normal path must consume it.

```json
["block",
  ["lease","conn",["external","pool.acquire"],
    ["outcome"],
    ["external","pool.release",["ref","conn"]],
    ["external","pool.discard",["ref","conn"]]],
  ["return",["external","pool.reset_and_check",["ref","conn"]]]]
```

Here the suffix returns a Boolean indicating that reuse is safe.
Discard on uncertainty. For separate health, reset and pending-work flags,
use `std.resource.reusable`. The adapter must independently ensure the
descriptor is safe to transfer. Checked exits run cleanup in reverse order.
A killed process cannot run a finalizer. Use explicit error handling when
a cleanup result matters.

Inspect `package_resources_checked` in application review. A direct operator
binding needs the native build to complete checking. Grant every operation,
including retain and cleanup. For explicit database builds use
`graphc.resource-links/1` with `protocols` (an empty object enables the
default owned rules). Exercise live cleanup separately from replay.

### Use runtime-sized collections

Read `graph.describe` with `{"topic":"memory"}`. Declare `"memory"` on the
function and its callers. Use `{"vector":"u8"}`, `"bytes"`, `"string"`,
`{"map":["i64","u64"]}` or `{"set":"u32"}` for owners. A function can
return an owner or accept a loan such as `{"view":"bytes"}` for reads
or `{"mut":"bytes"}` for exclusive writes. Pass the contents as a JSON
array, hex object (`{"hex":"00ff"}`), string, array of `key`/`value`
records or array of unique keys respectively.

This body has result `"bytes"` and takes no arguments. It reserves 16
bytes, writes one byte through a mutable loan and returns `{"hex":"41"}`.

```json
["let", ["alloc", "bytes", 16],
  ["let", ["mut", ["local", 0], ["push", ["local", 0], 65]],
    ["move", ["local", 1]]]]
```

The allocation needs 64 bytes including the descriptor. Use `memory_bytes`
on `graph.execute` to lower the session's per-case budget. Check `memory`
for `peak_bytes`, `budget_bytes` and `allocations`. To handle a full arena
in the graph, wrap `alloc` with `try_alloc` or test the Boolean result of
`try_reserve`, `try_push`, `try_extend` or `try_insert`. An unhandled failure
reports `allocation` and discards results for the whole batch.

For large inputs, upload bytes with `graph.input`, pass `input_digest`,
declare `["input","memory","output"]` and read `["input_view"]`. A
`slice` keeps its source alive without copying. `each` binds the
accumulator, element and zero-based index as locals 0, 1 and 2. Use
`emit_bytes` and `graph.output` for large results. The MCP message limit
still applies to inline JSON arguments and return values. See the
[operation reference](rfcs/0047-owned-collections.md) and
[working parser and aggregator](../examples/group_records.py).

For input larger than a single snapshot, pass `stream` with ordered
`fixtures` and `args: [initial_state]`. Each fixture reference pins a UUID
and digest. A worker retains the mutable state across chunks, including
lines that cross fixture boundaries. Use `lines: true` for complete lines
and handle the final drain calls to serialize results in pages. After
success, read `graph.output` with the returned digest and byte offsets.
Only outputs up to 16 MiB can become a single `graph.input` snapshot.
The [JSON Lines example](../examples/group_jsonl.py) groups by runtime
strings and borrows nested vectors for in-place sorting.

Contracts can check bounds, slices and reads through immutable helpers,
including consistency between a table's keys, lookups and iteration.
For local allocations in a call-free entry with inline arguments
and result, use `["memory_limit"]` in `requires` or `ensures` and check
`["memory_used"]` or `["memory_peak"]` in `ensures`. A proof with
`memory_scope: "fresh_arena"` starts empty and ranges over budgets.
Use `counterexample.memory_bytes` to replay it. Keep these obligations
out of callee assumptions. Local table updates, iteration and sorting
have [bounded models](rfcs/0048-nested-storage.md). Use tests for
nested storage, larger sorts and owned returns. See the
[proof example](rfcs/0047-owned-collections.md#local-allocation-proofs).

### Build an application

Start `graph-mcp` in the application directory, or use `--project DIR`.
Select external sources with `--packages FILE` or `GRAPHC_PACKAGES`.
Grant `--allow-spec-changes` only to authorized authors. See
`graph.describe` with `topic=packages` for launch settings.

1. In an empty project call `graph.app_init` with
   `{"template":"service","checked":true}`,
   `{"template":"command","checked":true}` or
   `{"template":"tasks"}`. Edit the resulting source batches on disk.
   The manifest pins the module identity. `graphc.app.json` selects the
   local entry and maps aliases to direct public imports.
2. Call `graph.app_add` with e.g. `{"packages":{"web":"*"}}`. Review
   `changes`, `trust`, `operations` and `review`. Repeat with the same
   package map and `if_review` to install. Use `include_lock` for exact
   release records. All three starters work with the bundled compiler.
3. Check `graph.app_obligations` for
   [outstanding work](#check-application-obligations). Use
   `graph.app_test` or `graph.app_preview` after edits. Apply the
   returned `review` as `if_review` to `graph.app_install` or
   `graph.app_build`. Set `locked=true` to require an existing lock.
   Build returns a private executable path and artifact identities.
   Inspect the installed bindings with `graph.packages` and `stdlib.find`.
   Keep source edits in the batches. Independent store edits will cause a
   conflict at the next source build.
4. `graph.app_run` accepts typed `args`, `input` and `replay`. Fetch
   further output with `graph.output` on the same connection. For the
   service starter the default input is the startup event and state zero.
   Use the fixtures in `tests.json` for subsequent events. No generated
   code executes in the MCP server. Native builds require operator-selected
   `--app-native FILE` links. Only a separate operator launch can listen
   or grant native access.

See [application projects](rfcs/0065-application-projects.md) for CLI
equivalents and the approval format.

In source test arguments, expected values and replay data use
`{"graphc.bytes/1":["OK\r\n",0,255]}` for
[readable byte fixtures](rfcs/0069-readable-byte-fixtures.md).
GraphC converts them to standard hex before verification.

### Run a task group

Use `graph.describe` with `{"topic":"tasks"}`. Pass its `changes` to
`graph.batch` in a new transaction. Save `refs.main`, verify the changes
and commit. Call `graph.execute` with that ID and `args:[]`. The two
producers return 24 and 18 and the join returns 42. For a source
project use `graph.app_init` with `{"template":"tasks"}`, then follow
the ordinary checked build workflow above.

1. Declare a pure function entry with `interface` and `tasks`. Set
   `format` to `graphc.tasks/1`, `workers` to 1–8 and `deadline_ms` to
   1–60000. The deadline covers a complete invocation. The worker's
   separate timeout also covers linking and the entire request.
2. Provide 1–16 `spawn` items. Give each a unique `channel`, a `call`
   UUID or batch reference, and `args` drawn from `["arg",index]` and
   `["channel",earlierName]`. Each channel holds one immutable value
   that several later jobs can read. The optional `channel_bytes` bounds
   the combined producer result frames, up to 8192 bytes.
3. Use `cancel_on_error:true` on a Result producer to send its success
   payload and propagate its error directly to the entry. The entry
   must return a Result with the same error type. Earlier declared
   failures win even when a later job finishes first.
4. Supply a single `join` with `call` and `args`. Every producer must
   feed the join directly or through another job. Use ordinary pure
   local functions and direct package exports. Keep native handles,
   mutable collections, streams and service steps outside this group.

Function summaries mark a task entry with `entry_only:true`. Select
`fields:["tasks"]` in `graph.query` to inspect the declaration.
`graph.compile`, build and run responses include a schedule digest. Use `tasks_started`,
`tasks_cancelled`, `tasks_skipped` and `parallel_groups` in `stats` to
inspect actual work. The join counts as a job. A cache hit contributes
no launches. See [RFC 0081](rfcs/0081-structured-task-groups.md) for
failure behavior, execution limits and the scope of proofs.

Cancellation can skip work that would have consumed another pending
Result. For two inputs that already carry obligations, inspect both
outcomes at the join as in [Rally's margin](../examples/rally_margin).
Use `graph.app_obligations` to locate pending values on an early exit.

### Develop workspace packages

Start `graph-mcp` in the working directory or select `--project DIR`.
Workspace methods operate on the nearest `graphc.workspace.json` and the
launcher's generated directory. The explicit `--db` mode has no workspace
access. MCP writes to sources, pins and catalog selections require
`--allow-spec-changes`. No method invokes package scripts, loads adapters,
installs a release into your project or supplies an execution grant.

| Method | Use |
| --- | --- |
| `graph.package_init` | Create a member with `name` and optional `version`. |
| `graph.package_test` | Check all sources, or just `member` and its dependencies. |
| `graph.package_preview` | Inspect release digests, changes, trust and adapter pins. Use `verbose` for public interfaces. |
| `graph.package_build` | Verify and select a local catalog. Pass `locked:true` for exact reproduction or `if_review` from a full preview. |
| `graph.package_add` | Propose `dependency` with optional `range` and consuming `member`. Omit member to add a root dependency. |
| `graph.package_upgrade` | Review one direct dependency or refresh all external pins when no dependency is specified. |
| `graph.package_audit` | Recheck exact pins, all selected artifacts, graph evidence and declared native source digests. |

For example, after scaffolding `demo.base` and `demo.web`, send
`{"dependency":"demo.base","member":"demo.web","range":"^0.1.0"}`
to `graph.package_add`. Inspect the returned `changes` and `trust`.
Repeat with `if_review` set to the returned `review`. The same two-step
protocol applies to upgrades. You can preview in the CLI and apply in
MCP or vice versa when the source inputs, tools, catalog selections
and policies agree. Pass the digest with `--if-review` on the CLI.
Write access is still required. The server checks that the proposal is
current. Failed verification leaves the previous selection usable.
Read `stats.test_executions`, `stats.solver_checks` and `stats.query_reused`
separately. Set `include_lock:true` for the portable lock.

Author `graph.json`, `tests.json`, optional `contracts.json` and
`exports.json` in each member. The [workspace RFC](rfcs/0064-package-workspaces.md)
describes their schemas. When the operator is ready to consume the
result, restart MCP to discover the local catalog or select the generated
`sources.json` explicitly. Review installation using the ordinary
package methods below. A native adapter also requires the explicit CLI
action `graphc package adapter NAME --out NEW_OBJECT` and a separate
operator-reviewed link and launch.

### Use graph packages

For a custom selection of the [standard library](stdlib.md), have the launcher run
`graphc stdlib build DIR --config NEW_FILE` and pass `--packages NEW_FILE`
to the CLI session or MCP server. `graphc stdlib list [PACKAGE]` describes
the public names, UUIDs, effects and guarantees. The graph still selects
its packages through a manifest or lock.

For [semantic discovery](semantic-library.md), start with `graph.describe`
and `topic: "stdlib"`. Pass the returned `example` to `stdlib.find`. Use
`stdlib.check_compatibility` for unresolved requirements. Inspect contract
and evidence references before reviewing a plan from `stdlib.compose`.
Plans and proposals return candidate edits. They do not update a draft.

Call `graph.packages` to list installed releases and public UUIDs. Use
`name` to select one package, `verbose` to inspect signatures, guarantees
and imports, and `include_lock` to retrieve its exact dependency lock.
Call public functions from direct dependencies with `["call",uuid,...]`.
Keep changes to the application's own bindings.

With a configured launcher, `graph.package_catalog` lists available releases.
Pass a [manifest](../examples/packages/app.json) to `graph.package_resolve`.
Preview `graph.package_install` with its `lock`. For an existing installation
use `graph.package_update`. Inspect the changes, verification and compatibility
results. A successful preview returns a `review` digest. In a session with
specification access, repeat the same request with `tx`, `preview: false` and
`if_review` set to that digest. Or send `tx` and `review` to
`graph.stage_review` in the same session. Publish with `graph.commit`. See the
[workflow](../README.md#install-a-versioned-graph-package) and
[package formats](rfcs/0049-versioned-packages.md).

### Work with inline sequences and numbers

- A vector with descriptor `{"vector":"u8","capacity":8}` accepts a JSON
  array of zero to eight integers in `0..255`. Construct an empty vector
  with `["vector","u8",8]` or use `["literal",{"vector":"u8","capacity":8},[1,2]]`.
  Use `["append",["arg",0],["literal","u8",42]]` to extend it.
- A `{"string":8}` argument accepts a JSON string. Use
  `["literal",{"string":8},"λ🌡"]` for literal text in a body.
  `["string",8,955,127777]` constructs the same value from scalar codes.
  `at`, `put` and `append` use `i64` code points. A zero code point is data.
- `length`, `capacity`, `slice` and `concat` work on vectors and strings.
  Slice takes a start and count. Concatenation preserves the left capacity.
  Check length against capacity before appending, or handle a `capacity` guard.
- A bare integer is `i64` or, above `INT64_MAX`, `u64`. A bare `1.0` is
  `f64`. Use `["literal","i16",-42]` or `["literal","f32",0.25]` to specify
  a different type. Arithmetic requires matching operands. Use
  `["cast","f32",["arg",0]]` for an explicit conversion.

Pass the `changes` from [the temperature batch](../examples/temperatures.json)
and your draft's `tx` to `graph.preview`. Save the UUID in `refs.convert`.
Pass `tx` and the returned `review` to `graph.stage_review`, then call
`graph.execute` with the same `tx`, the saved UUID as `id` and
`["København",[-9,0,83]]` as `args`. The result is
`{"label":"København °C","values":[-2.25,0.0,20.75]}`.

To keep only negative readings, declare one parameter and a result of
type `{"vector":"i16","capacity":8}`. This body returns `[-6,-2]` for
`[-6,0,9,-2]` and an empty vector if all readings are nonnegative.

```json
["fold", 8, ["length", ["arg", 0]], ["vector", "i16", 8],
  ["let", ["at", ["arg", 0], ["local", 1]],
    ["if", ["lt", ["local", 0], ["literal", "i16", 0]],
      ["append", ["local", 1], ["local", 0]],
      ["local", 1]
    ]
  ]
]
```

The fold starts with an empty vector. In the `let` initializer, local 1
is the loop index. The binding then makes local 0 the current reading and
local 1 the accumulated vector. Each step appends at most one element,
so the result always fits the input capacity.

### Input and output bytes

For an HTML template or other fixed text, give the function the `output`
effect and use `emit_text`. This body needs no parameters or arena. It
returns the UTF-8 byte count as `i64`.

```json
["emit_text", "<!doctype html><html lang=\"en\"><title>Hello</title><h1>Hello 🌍</h1></html>"]
```

The 64-slot limit applies to inline values, including the combined
elements of nested arrays. Static text can total 1 MiB per function.
The MCP request limit includes JSON syntax and escaping. Combine
fragments using `let`, `if`, calls or `add` of their byte counts, as in
the [status page](../examples/html.json). Output is verbatim. Escape
any dynamic text for its HTML context before including it. For dynamic
bytes pass `{"view":"bytes"}`, add `memory` to the effects and use
`["emit_bytes",["arg",0]]`. See [RFC 0056](rfcs/0056-static-text.md).

For a function declaring the `input` effect, supply a read-only snapshot with
`"input":"text"` or `"input":{"hex":"ff00"}` in `graph.execute` and
`graph.add_test`. Use `["input_length"]` and `["byte",i]` to access it.
The `input` field is shared by all cases in `inputs`. Never pass paths or
open files to the server. See [input snapshots](rfcs/0017-input-snapshots.md).
For a larger execution input, use [graph.input](rfcs/0029-session-input.md)
to upload chunks or reuse a previous result by digest. Pass the completed
`input_digest` to `graph.execute` in the same session. To keep the data, use
[graph.fixture](rfcs/0030-fixtures.md) and pass its `reference` as `input`
or `expected_output`. The graph, signed cache and history can contain the
full fixture in cleartext.

For a byte writer declare `"effects":["output"]`, or
`"effects":["input","output"]` for a transform. `["emit",x]` appends one
byte and returns its i64 value. Set `expected_output` in unit and integration
tests, even for an empty byte string. Properties and postconditions can
check `["output_length"]` and `["output_byte",i]`. Read the
[output semantics](rfcs/0023-output.md) before relying on call contracts.

### Author a service

Ask `graph.describe` for `{"topic":"service"}`. Copy `entry` for
inline state or `collection_entry` for mutable storage. The response
includes the typed event, action, state and effects. New projects
include [`std.net` and `std.http`](stdlib.md#tcp-and-http). Run
`graphc init` before starting MCP. A project with the older lock keeps
its selected packages until an [explicit update](upgrade.md#add-tcp-and-http-to-an-existing-project).

1. Select the operations with `stdlib.find`. Require only evidence
   the selected function carries. For example, `net.send` has a proved
   record construction contract when its timeout is in range. The
   [example](../examples/web_server.py) uses unit evidence for the
   HTTP parser and checks the actual response bytes in a handler test.
2. Delegate ordinary events to `net.advance(event)`. On `received`,
   call `http.read_request(max_body)`. If the status is zero request
   more bytes. On 200 route the complete request with `http.route` and
   the same `["input_view"]`. Serialize a response or an error and
   return `net.send(event.peer, 5000)`. Count successful sends on `sent`.
3. Use `graph.execute` or `graph.add_test` with `args: [event,state]`,
   `input` and, for tests, `expected` and `expected_output`. The
   `start` event and synthetic handles work offline. Preview the changes,
   stage the review, verify and commit. Creating tests requires
   specification authority.
4. [Build the standalone executable](../README.md#build-a-standalone-http-server)
   and launch it with `--listen 127.0.0.1:0`. Read the actual port from
   the `listening` event. No MCP call grants network access.

The service preserves state for the lifetime of the process. Supply
`--state JSON` for nonzero initial state or any collection. To avoid a
private seed in argv, use `--state -` and pipe one JSON value through
EOF before startup, at most 1 MiB. Use
`--step-ms` and `--connection-ms` to bound computation and each peer's
whole lifetime. A failed step discards state changes and staged output.
External effects may already have occurred.
A successful step commits before the requested I/O. Stop with `SIGINT`,
`SIGTERM`, `net.stop()` or a connection limit. See the [service
protocol](rfcs/0057-tcp-services.md) for the action layout.

Choose the [scheduling model](rfcs/0059-service-scheduling.md) at launch.
`--concurrency N` allows overlapping peers with serialized shared state.
Treat each handler step as one atomic update. Other handlers may run
between a send and its completion. For independent sessions, choose
`--state-scope peer` to start every task with its own launch state and
`--workers N` for parallel steps. Never reuse a peer handle in another
task. Bound each peer's input and reply with `--peer-bytes`, total retained
payloads with `--buffer-bytes` and graceful draining with `--shutdown-ms`.
Read peak resource counts and overloads from the `stopped` event.

For a [package transport](rfcs/0061-service-transports.md), inspect
`graph.packages` with `verbose:true` and read `manifest.transport`.
Use `graph.describe` topic `native` for `transport.links_template`.
Pin the package and reviewed adapter in a local operator document, then
link using `--service --native FILE`. Grant the additional capability
and required paths on launch. Use `--handshake-ms` to bound negotiation.
Each negotiating connection occupies a slot. Handlers receive ordinary
events and plaintext. Failed handshakes never produce `accepted`.

### Use an external capability

Ask `graph.describe` for `{"topic":"capabilities"}` to see granted
interfaces and budgets. The optional `capabilities` field on a function
is a map from operation names to `{params,result}` with optional
`buffers` for collection transfers. Supply the same
resolved declarations on callers and public exports. Check
`resolved_capabilities` with `graph.query` if the function uses shared
types. The following payload reads a double-precision temperature.

```json
{
  "interface": {"params": ["u32"], "result": "f64"},
  "effects": [],
  "capabilities": {
    "sensors.temperature": {"params": ["u32"], "result": "f64"}
  },
  "body": ["external", "sensors.temperature", ["arg", 0]]
}
```

For the [complete sensor program](../examples/sensor.json), send
`{"entry":"fahrenheit","args":[42],"live":true}` to `graph.execute`
only when live access is intended. Save the returned `replay` object.
To repeat the observation, send the same entry and arguments with
`replay` and omit `live`. A missing grant or replay mismatch fails the
request. No provider is invoked during replay.

Supply `replay` on every `graph.add_test` for an external function. A
batch recording covers all cases in order. Even an untaken external call
requires the declaration and a recording with an empty `calls` array.
Keep sensitive recordings out of shared tests. Verification always uses
the test's recording. Formal proofs of functions with external requirements
are unsupported. See [the full protocol](rfcs/0044-external-calls.md)
for limits, failures and the CLI example in the [README](../README.md#call-a-host-service-and-replay-its-result).

### Transfer variable-length data

Use the memory effect or request inference. A capability accepting a
borrowed byte slice and returning an owned string can declare

```json
{"params":[{"view":"bytes"}],"result":"string",
 "buffers":{"lifetime":"call","inputs":[65536],"result":4096}}
```

Declare limits in bytes. Use zero for each inline position. Input limits
sum to at most 65,536 bytes and the result has its own 65,536 byte limit.
Collections may be `bytes`, `string` or `{"vector":"i64"}`. Lend an
immutable `borrow` or `slice` for the duration of a call. A returned
collection is a new owner. Construct a string with `["text_literal","π"]`
or its UTF-8 bytes with `["bytes_literal","π"]`. Use `try_alloc` for
recoverable literal allocation failure. See the [transfer contract](rfcs/0063-bounded-native-transfers.md).

### Use a native package

Ask `graph.describe` for `{"topic":"native"}` to get a typed
`contract_example` and an operator `links_template`. Find a compatible operation
with `stdlib.find` using `external:"native"` and `trust_external:true`.
Inspect `checks.external` for the library, version, options, assumptions and
ownership modes. With `graph.packages`, set `name` to the returned
package and `verbose:true` to retrieve its complete `manifest.native`.
Call the exported GraphC functions. Keep the matching capabilities on
every caller. A handle must come from a live creator in the same command
or service step. A release consumes it, including any copies.

Use `graph.execute` with a typed recording for offline checks. The MCP
server cannot load adapters. A native plan still needs a reviewed
`graphc build [DB] [--service] --native FILE --exe NEW_FILE` and one
`--grant NAME` per operation at launch. A worker provider grant cannot
replace a native binding. See the [SQLite example](../README.md#link-a-native-package)
and [ABI and trust model](rfcs/0060-native-package-bindings.md).

Use `graphc.native/2` for any buffered operation. A linked command
accepts `--record NEW_FILE` alongside its explicit grants. Use the
recording with `graphc run --replay FILE` or as `replay` in a test.
The format is `graphc.replay/2` when any declared operation has buffers,
`graphc.replay/1` otherwise. A recording covers up to 256 calls and
256 KiB of JSON. It can contain sensitive data. Services cannot record.

If `manifest.native.options` is present, use `graphc.native-links/2`.
Include `library_dirs` on every binding and set `transport` to `null`
for commands and plain TCP. The launcher must pass one `--option NAME VALUE`
per option. A string label requires an absolute path. `graphc.package/4`
also supports [typed options](rfcs/0066-typed-native-options.md) for a
specific environment name, DNS name, numeric address or port.
Keep credentials out of operator documents,
snapshots, arguments, diagnostics and verification recordings.

An application protocol can use `graphc.package/5` to
[forward a native dependency](rfcs/0067-forwarded-native-contracts.md).
Inspect `native_dependency` and the provider's actual manifest and link
only that provider. The wrapper must call a public export and cannot add
external sites or change its assumptions.

### Select a view

Omit a selector to read the main branch. Otherwise choose **one** of `tx` (draft),
`branch` (current named root) or `snapshot` (local committed integer ID). A returned
`commit` or `committed` number identifies a local historical snapshot. A returned
`snapshot` **digest** identifies its semantic content and can match on another machine.
Page results use `limit` (1–100, default 25) and zero-based `offset`. Pass the returned
`next` as the next offset. Pin a commit to paginate across concurrent writes.

| Operation | Arguments and behavior |
| --- | --- |
| graph.describe | Discover the overview, expression grammar, payloads, active policy or an executable example with optional `topic`. No graph data is read. |
| graph.requirements | Inspect the launch policy. Lists subject rules, pinned test or contract revisions and required analyses. Optional `id` filters that list. Global rules always apply. |
| graph.packages | List installed libraries and public functions. Optional `name`, `verbose` and `include_lock`. |
| graph.package_catalog | List releases in trusted sources. Optional `name`. |
| graph.package_resolve | Resolve a `manifest` or check an exact `lock` against the catalog. Returns the lock and its digest. |
| graph.package_install, graph.package_update | Preview linking a `manifest` or `lock` under the launch policy. Installation preserves pins. An update checks affected public functions for equivalence. With specification access, stage using `tx`, `preview: false` and optional `if_review` or use `graph.stage_review`. |
| graph.search | Optional `text` matches a case-sensitive display name substring or canonical UUID prefix. Set `match` to `name` for exact display names or `id` for UUID prefixes only. Filter by `kind`. Returns stable IDs and local revisions. |
| graph.exports | Discover protected public names, module UUIDs, target IDs and the default entry. Filter by exact `name` or `module`. `verbose` adds signatures, effects, capabilities and pinned contract revisions. External entries have `requires_worker` for ordinary exports. Standalone execution requires a native binding. |
| graph.component | Preview the bindings of one `module` by UUID. Use `kind` to filter the listing. The `counts` and `component` digest always cover the whole library. |
| graph.query | `id`, optional `fields`. Defaults to payload and attached obligations. Select `metadata`, `body`, `tasks`, `interface`, `resolved_interface`, `layout`, `effects`, `capabilities`, `resolved_capabilities`, `contract`, `invariant`, `input`, `expected_output`, `replay`, `resources`, `dependencies` or `fingerprints` as needed. |
| graph.expressions | Page through the typed expressions of function `id`. Select by `expression_id`, `path` or `site` with relative `depth`. Filter on `operation` or a call or constant `target`. Set `verbose` for the selected body, scope and full type. |
| graph.find | [Search across functions](#refactor-a-graph) by typed `pattern`, `operation`, `target`, `type`, `capability` or duplicate `group`. Select an analysis with `mode`. |
| graph.dependencies, graph.dependents | Direct typed outgoing or reverse edges of `id`. |
| graph.impact | Conservative transitive dependents of `id`, with distance and the first edge discovered. Actual query reads determine cache reuse. |
| graph.begin, graph.abort | Begin on optional `branch`. Abort takes `tx`. |
| graph.create | `tx`, `kind`, `payload`, optional `id`, `name`, `metadata`. Executable, obligation and export edges are derived. Typed constants have no outgoing edges. Other node kinds support opaque payloads and explicit `dependencies` of `{target,kind}` pairs. |
| graph.mutate | `tx`, `id`, a new `body` or complete `payload`, optional `if_revision`, `name` or replacement `metadata`. Local `edits` by `expression_id` or `path` require `if_revision`. |
| graph.extract | `tx`, `id`, `if_revision`, `name`, either `expression_id` or `path` and optional `helper_id`. Inspect `preview` first to see the inferred interface, captures, effects and impact on contract assumptions. |
| graph.add_test | `tx`, `subject` and suite fields below. Optional test `id`, `name`, `metadata`. Include `replay` for an external subject. |
| graph.remove | `tx`, `id`, optional `if_revision`. Requires specification access. |
| graph.preview | Check `changes` with optional `refs` against an optional `tx` or `branch`. Supply `if_base` to require a local commit. Returns a [review digest and impact summary](rfcs/0031-batch-review.md) with paginated diff rows. Use `if_review` for later pages. |
| graph.refactor | Preview and verify 1–32 ordered `steps` against a branch or draft. Add `equivalence: true` to require a proof. Inspect `affected`, `impact`, `equivalence` and `verification`. Stage by `review` or pass `tx`, `preview: false` and an optional `if_review`. |
| graph.stage_review | Recheck and stage the latest preview with `review` and `tx` in the same session. A draft preview requires the same handle. Call `graph.commit` separately. |
| graph.batch | `tx`, optional `refs`, `summary_only` and `if_review`, `changes` array of 1–256 create, mutate, add_test or remove requests. Each entry has `op` and `args` without `tx`. Use a batch for forward references or recursion. |
| graph.instantiate | Supply a template `id` and [semantic bindings](#instantiate-a-semantic-template). Inspect `laws` and preview the proposed changes. |
| graph.differentiate | Supply a function `id` and [derivative request](#differentiate-a-numerical-function). Preview the changes and use the returned `entry` after staging. |
| graph.profile, graph.optimize | [Measure a workload](#select-or-specialize-from-an-observed-workload) with `id` and `inputs`. Pass the profile and digest to the optimizer in `request`. |
| graph.compile | Optional `id` or public `entry` compiles the call closure. Default compiles all functions. Object digest and size per unit. Use `emit="simd"` for [CPU packing diagnostics](#cpu-performance-with-ordinary-mcp-calls). Set `emit` to `mlir` or `llvm_ir` for one function, up to 512 KiB. Optional `triple` selects a [compilation target](rfcs/0028-cross-targets.md) for this call. For a single GPU kernel use [`gpu_mlir`, `metal` or `wgsl`](#run-a-gpu-kernel). For a browser module use [`wasm`](#run-a-graphc-application-in-the-browser) or [`webgpu`](#check-webgpu-against-webassembly). |
| graph.input | Start with total `bytes` and `data` up to 256 KiB. Continue with `upload`, `offset` and `data`. Or pass `output_digest` to copy a previous output. Optionally pin `expect_digest` at the start. |
| graph.fixture | Stage the completed upload by `tx` and `input_digest`. Optional root `id`, `name`, `metadata`. Returns a durable `reference` with fixture UUID and byte digest. |
| graph.execute | Select `id` or public `entry`. Supply one `args` array for one typed `result`, or 1–256 `inputs` arrays for ordered `results`. External calls require `replay` or `live: true` with host grants. A batch shares a worker and deadline. On macOS, [GPU batches](#run-a-gpu-kernel) accept `device` set to `metal` or `metal_checked`. For [streams](rfcs/0048-nested-storage.md#session-protocol), use `args: [initial_state]` with `stream` and either inline input, `input_digest` or `stream.fixtures`. Optional `memory_bytes` limits the fresh arena for each case. A guard diagnostic includes the zero-based `case`. Writers return `output` or `outputs`, each with `bytes`, `digest` and a UTF-8 or hex `data` window. |
| graph.async_start, graph.async_send, graph.async_status, graph.async_poll, graph.async_close | [Run a task tree](#run-asynchronous-tasks) from a committed environment, send root events, drain emissions and reap unfinished work. |
| graph.live_start, graph.live_step, graph.live_status, graph.live_stop | Start a [live instance](#update-a-running-application) with `id` and `state`. Step by `event` using the active instance and counters. |
| graph.live_checkpoint, graph.live_resume, graph.live_history, graph.live_receipt | [Attach and recover durable state](#recover-event-state) and retrieve previously committed actions under an operator journal grant. |
| graph.reload | Preview a [state transfer](#update-a-running-application) with the latest counters. Apply it using `if_review`. |
| graph.output | Use a `digest` from the last execution in this session and its `next` as `offset` to read another byte window without rerunning the program. |
| graph.verify | Check the whole snapshot, one `module`, or one `id`. Explicit `policy` is available for snapshots and modules. `verbose` includes successful evidence and query stats. Results and diagnostics paginate separately with the same offset. |
| graph.adequacy | Check a [contract relation](#challenge-a-specification) against an optional `intent`. Inspect the admitted witnesses independently of body verification. |
| graph.mutation_test | [Check for test gaps](#find-gaps-in-a-test-suite) and optionally generate regression tests that catch surviving mutations. |
| graph.discover_invariants | Infer [loop or intermediate facts](#discover-inductive-or-intermediate-facts) for `id`. Inspect `established` before using any proposed changes. |
| graph.release_plan | [Review a committed native program](#review-a-release) and return its exact artifact, evidence and transfer pins. |
| graph.validate_translation | Compare [LLVM IR](#validate-the-lowering), [CPU objects](#require-a-reviewed-cpu-object), [linked WebAssembly](#check-linked-webassembly) and [device kernels](#check-gpu-code) with the graph for `id`. The CPU stages accept an optional `triple`. Inspect `modules` and any counterexample. |
| graph.verify_temporal | Check [event sequences](#check-event-sequences) from `request.initial`. Inspect the event alphabet and fairness assumptions. |
| graph.information_flow | Inspect [classifications and policy sources](#trace-classifications-through-packages) reachable from a function `id`. |
| graph.verify_crash_consistency | Check a [storage plan](#check-crash-consistency) under interrupted writes and recovery. Specify the observation, reference and atomic unit. |
| graph.verify_distributed | Check a [receiver](#check-repeated-and-reordered-delivery) under the requested message, ordering, replica and fault model. |
| graph.certificate, graph.check_certificate | Obtain a [theorem pin or proof](#export-and-check-an-executable-proof) for a contract `id`. Recheck `request.certificate` against the selected graph. |
| graph.equivalence | Compare `id` with `target` or compare the same UUID with `from` or the draft base. Optional `requires`, `left_contracts`, `right_contracts` and `verbose`. Only `proven` sets `ok`. |
| graph.smt | Render one contract or proof `id` without verification. Select `part` as `domain` or `violation` for script text and follow the returned `next` byte offset. |
| graph.evidence | Read matching cached evidence for `id` without executing checks. Optional `verbose` includes details. Use `from` for a previous committed view. |
| graph.explain | Inspect a query identity, cache status, origin and paginated dependency reads for `id`. Optional `query`, `triple` and `verbose`. |
| graph.counterexamples | Resolve and list failed observations and solver witnesses, optionally scoped to one `id`. |
| graph.diff | Compare a draft to its base or specify `from` as a committed snapshot number. Omit `id` for changed facets and known evidence. Supply a function `id` for changes to individual expressions. |
| graph.commit | `tx`. Recheck permissions and the launch policy. Publish with compare-and-swap. Failed checks leave the draft editable. After a head conflict, begin a new transaction. |
| graph.branch | Create `name` from a committed branch or snapshot. |
| graph.branches | List current branch heads in name order. Each item has `branch`, local `commit` and semantic `snapshot`. |
| graph.history | List first-parent commits newest first from a branch or pinned snapshot. Supply `id` to see changes to one binding. Set `verbose` for the selected head's `merge_parents`. |
| graph.merge | Stage compatible changes from `source` into `tx`, including independent edits to one function. Pin the source commit with `if_source`. Inspect `conflict_details` on overlap. |

For a known UUID, use `graph.query`. If only its prefix is available,
`graph.search` with `"match":"id"` bypasses display names entirely. Use
canonical lowercase digits and include dashes at the normal UUID positions.
Exact name searches can have several matches. The names are for discovery
and may change without changing the semantic snapshot digest. Pin the
numeric commit when paging.

For a public entry, copy `public_interface` from `graph.exports` to
`expect_interface` in `graph.execute` or `graph.compile` to check the binding.
The `entry` argument only accepts protected names. A function's display name
can change independently. A trusted editor can use `graph.describe` with
`"topic":"module"` to get an export declaration for the example batch.
Adding or changing [protected exports](rfcs/0024-public-exports.md) requires
specification access. A whole-snapshot policy still checks each contract.

Use [the expression grammar](rfcs/0004-executable-semantics.md) for bodies. A contract
payload has `subject` and `contract` with `requires`, `ensures` and `assumptions`.
Use Boolean graph expressions in `requires` and `ensures`. `assumptions` is a
list of proved contract UUID references (or `$name` batch references, resolved
before validation), not expressions or argument names. Use `[]` for a
contract that depends on no other contract.
The last field lists distinct callee contract UUIDs. Supply at least one per
direct callee. Each must be proved, their preconditions must cover every
reachable call, and overlapping cases contribute all their guarantees.
For example, separate lower and upper bounds can establish an exact return.
To depend on a smaller guarantee, create a [projection](rfcs/0079-guarantee-projections.md)
on the same pure inline subject. Add `"projection":"graphc.guarantee/1"`
beside `contract`, state the exact domain and guarantee needed, and name
one to sixteen source contract UUIDs in `assumptions`. Use the new
contract UUID as the caller's premise. A source change that preserves
the selected property and depth can reuse the caller's proof.
For one unconditional outer fold,
an optional [loop invariant](rfcs/0026-loop-invariants.md) sits alongside `contract`.
Use `["local",0]` for the accumulator and `["local",1]` for the completed count.
A proof request has just a `contract` UUID.

Use [`["proof_index"]`](rfcs/0033-proof-index.md) in `ensures` or `invariant`
to check a property for every i64. All occurrences denote the same arbitrary
word. Restrict reads to valid positions with `if`. Check
`counterexample.proof_index` and, for an inductive step, `counterexample.index`.
The proof index is never an argument to `graph.execute`.
Examples and a reference to every tool are available without retrieving a whole program.

### Edit one expression

With a transaction open, call `graph.expressions` with `tx`, the function `id`
and an `operation` such as `"add"`. Inspect one matching `path` with
`"depth":0,"verbose":true`. For an addition `["add",["arg",0],1]` at the root,
use the returned revision and this request to replace the constant.

```json
{"op":"graph.mutate","args":{
  "tx":"<handle>","id":"<function UUID>","if_revision":"<revision>",
  "edits":[{"path":"/2","body":2}]
}}
```

A path starts at the function body. `""` selects the whole body. Only expression
sites can be changed. Up to 256 disjoint replacements apply atomically.
A diagnostic can include the failing `location.field`, `location.path` and
`location.operation` in the candidate. A type error in an edit leaves the previous
draft intact. Use `graph.describe` with `"topic":"expressions"` for a compact
example. See [the path rules](rfcs/0018-expression-paths.md).

Each row also carries an `expression_id`. Save it with the function UUID to
find the same occurrence after a move. Resolve it in the current draft and
review the current body and scope before sending a replacement.

```json
{"op":"graph.expressions","args":{
  "tx":"<handle>","id":"<function UUID>","expression_id":"<saved UUID>",
  "depth":0,"verbose":true
}}
```

```json
{"op":"graph.mutate","args":{
  "tx":"<handle>","id":"<function UUID>","if_revision":"<current revision>",
  "edits":[{"expression_id":"<saved UUID>","body":4}]
}}
```

If the ID no longer exists, inspect the new body. Reusing the old path can
change a different expression. You can mix paths and IDs in one `edits`
array. Each edit selects exactly one site in the original body.

### Compare functions and revisions

Run `python3 examples/equivalence.py --bin build/dev` for a complete MCP
example. For a CLI comparison, create a store with two functions that
increment a number once and twice, respectively.

```sh
db="$(mktemp -d)/compare.sqlite"
cli=build/dev/graphc
"$cli" apply "$db" < examples/release.json
"$cli" call "$db" graph.equivalence --args '{
  "id":"20000000-0000-4000-8000-000000000001",
  "target":"20000000-0000-4000-8000-000000000002"
}' || test "$?" -eq 2
```

Expect `disproven`, CLI exit code 2 and `details.counterexample.args`
equal to `[0]`. The left function returns 1 and the right returns 2.
Replay the arguments and any `input` using `graph.execute` on each view.
For a guard, inspect that side's `node`, `site` and `location`. Use the
returned `expression_id` and `revision` to target and pin the next edit.
For a byte difference, inspect `offset`, `left_byte` and `right_byte`.
Large buffers can be omitted from the witness.

| What to compare | Arguments to `graph.equivalence` |
| --- | --- |
| Two functions in one view | `id` and `target`, optionally with `branch`, `snapshot` or `tx` |
| A function before and after draft edits | `id` and `tx`, omitting `target` |
| An older commit against a branch, commit or draft | `id` and `from`, plus the right view and an optional different `target` |

By default the comparison covers every canonical argument tuple and every
admissible byte input. To narrow the claim, supply a total, nonempty
precondition such as `"requires":["ge",["arg",0],0]`. Equality covers
successful typed returns and output, or the same first guard reason. The
checker requires matching resolved signatures and effects. A proof may
use a previously established equivalence through unchanged callers.

The `storage_congruence` mode can cover nested owners, mutable loans and
collection results. Check `details.premises` for the non-writing helpers
proved separately and `details.scalar_checks` for local scalar comparisons.
Use an unconditional comparison without contract summaries. Changes to
the allocation or mutation sequence can leave the result `unsupported`.
See [RFC 0050](rfcs/0050-standard-library.md#storage-congruence).

When a rewrite changes a caller around a large, unchanged helper, the
checker can prove the rewrite for any behavior of that helper. The
`shared_calls` mode lists those helpers under `details.callees`. Each
can still fail. If the solver needs to know what a helper returns or
when it succeeds, the comparison may give `unknown`.

For large computations, list contract UUIDs under `left_contracts` and
`right_contracts`. Each list applies only to its own view. At each named
subject, the checker proves the listed contracts and uses their guarantees
in place of the implementation. A summary can describe the root itself.
All selected subjects must be reachable before expansion stops. On
`unknown`, a model with `abstract: true` may reflect a weak guarantee.
Try exact expansion without summaries or strengthen the missing fact.
`unsupported` and `timeout` leave the claim open. External capabilities
are unsupported. The checker never starts a provider or execution worker.

For native clients, construct `graphc::EquivalenceChecker` with a store
and two snapshots, then call `compare(left, right)` or pass a precondition
as the third argument. Inspect `result.proven()` before relying on the
result. See [the C++ header](../include/graphc/Verification/Equivalence.h)
and [RFC 0046](rfcs/0046-equivalence.md) for proof and resource limits.

### Refactor a graph

This example rewrites `x + 1` as `x - (-1)` in a program with two tests
and two contracts. The CLI exposes the same selectors and refactorings as
MCP and the native session.

```sh
work=$(mktemp -d)
db="$work/review.sqlite"
cli=build/dev/graphc
"$cli" apply "$db" --policy critical < examples/release.json
"$cli" call "$db" graph.find --args '{"pattern":["add",{"bind":"x","type":"i64"},1]}'
cat > "$work/steps.json" <<'JSON'
{"equivalence":true,"steps":[{
  "action":"replace",
  "pattern":["add",{"bind":"x","type":"i64"},1],
  "replacement":["sub",{"use":"x"},-1],
  "expect":1
}]}
JSON
"$cli" preview "$db" --policy critical < "$work/steps.json" > "$work/preview.json"
python3 -m json.tool "$work/preview.json"
```

Review `steps` for match counts and generated helper IDs. The `affected`
page includes unchanged callers and obligations. `impact` reports separate
compilation candidates and changes to cached evidence before verification.
Here both functions depend on the change and only the increment function
needs consideration for recompilation. The checker proves the arithmetic
rewrite once and reuses it at the unchanged caller. The two successful rows
appear in `equivalence.items`. Only `equivalence.status` of `proven` lets
the program's existing checks run. `verified` is false if those checks
fail or are skipped.

Omit `equivalence` for an intentional behavior change. Set it to `true`
to compare every affected existing function and transitive caller over
the full domain, including when `verify` is false. To preserve selected
entries while deliberately changing an internal interface, use
`"equivalence":{"roots":["<entry UUID>"]}`. Only those roots are covered.
This object can include `left_contracts` and `right_contracts` for use
from each selected root. The gate accepts up to 256 roots.
An unproved comparison returns `equivalence.failure` even outside the
requested page. It leaves the draft unchanged and issues no review.

After review, pin both the base and review digest when publishing.

```sh
python3 - "$work" <<'PY' | "$cli" apply "$db" --policy critical
import json, sys
from pathlib import Path
work = Path(sys.argv[1])
plan = json.loads((work / "steps.json").read_text())
review = json.loads((work / "preview.json").read_text())
print(json.dumps(dict(plan, if_base=review["base"], if_review=review["review"])))
PY
```

In an MCP session, pass the contents of `steps.json` to `graph.refactor`.
A successful preview leaves the head and any open draft untouched. Send the
returned `review` and a `tx` from `graph.begin` to `graph.stage_review`.
Finish with `graph.commit`. If the preview used a draft, keep its original
handle. A session remembers only the latest successful preview. Across
sessions, send the same steps, verification choice and equivalence option
to `graph.refactor` with `preview: false`,
`tx` and `if_review`. Publication always rechecks permissions, policy and
the branch head.

Use `graph.describe` with `{"topic":"refactor"}` for examples and the
[temperature walkthrough](../examples/temperature_refactor.py) for a
complete MCP client. Common `graph.find` arguments include the following.

| Request | What to inspect |
| --- | --- |
| `{"operation":"call","target":"<UUID>"}` | Each call site with its owner UUID, revision, expression UUID and current path. |
| `{"mode":"callers","target":"<UUID>"}` | Direct and indirect callers with shortest path distances. |
| `{"mode":"capability","capability":"sensors.temperature"}` | Functions that read the sensor and all callers above them. |
| `{"mode":"duplicates","min_size":3}` | Typed shapes. Pass a returned `group` to the default query mode or an extraction step. |
| `{"mode":"unused_parameters","id":"<UUID>"}` | Unread parameter indices in this implementation. Predicates can still depend on them. |
| `{"mode":"unreachable","roots":["<UUID>"]}` | Functions outside public and explicit roots. `mode: "unused"` also protects obligations, policy roots and other retained references. |
| `{"mode":"impact","ids":["<UUID>","<UUID>"]}` | Joint impact on consumers and public names, even without cached evidence. |

Use `id`, `ids` or `module` to scope expression searches. A pattern can use
`{"any":true}` or `{"bind":"x"}` in any operand position. Additional
constraints include `operation`, `target`, `type` and `capability`. Repeated
names require the same structure and free local bindings. Literal payloads
and descriptors are opaque. Add `verbose: true` for matched bodies.

| Step | Behavior |
| --- | --- |
| `{"action":"extract","name":"double","pattern":["mul",{"bind":"x"},2]}` | Infer one helper and pass the matched `x` at each call. Specify `helper_id` to reference it in a later step. |
| `{"action":"inline","target":"<UUID>"}` | Inline calls with ordered argument evaluation. Optionally select callers or one `id` and `expression_id`. |
| `{"action":"signature","id":"<UUID>","params":[1,0,{"type":"bool","default":false}]}` | Reorder old indices and append a typed default. Omitting an old index drops it. Update callers, attached test inputs, predicates and public bindings. |
| `{"action":"replace","pattern":["add",{"bind":"x"},0],"replacement":{"use":"x"}}` | Substitute captured syntax. Reject nested matches unless `overlap` selects `outermost` or `innermost`. |
| `{"action":"prune","ids":["<UUID>"]}` | Remove selected unused declarations, including whole dead cycles. Without `ids`, require exports or explicit `roots`. |

Steps execute in order on one private fork. A diagnostic or failed
verification discards the entire attempt. Use `verify: false` to defer
the full check while authoring new obligations. Type checking and
authorization still apply. Changing a protected interface, adjusting
specifications or removing declarations requires `--allow-spec-changes`.
Refactoring never dispatches live provider requests. See
[RFC 0045](rfcs/0045-structural-refactoring.md) for limits, signature
conversions, selection restrictions and identity rules.

### Merge edits to the same function

1. Use `graph.branch` to start both editors from a shared commit. Each
   editor can work in a separate MCP session. Commit the source branch.
2. Read its `commit` from `graph.branches`. Pass that number as `if_source`
   to `graph.merge` with the source branch name and the target `tx`.
3. If `ok` is true, call `graph.diff` with `tx` and the function `id`.
   The rows show added or removed IDs, paths that moved, operations or
   attributes that changed, and edits to direct operand IDs. Read each
   `before` or `after` location with `graph.expressions` in its own view.
   Omit `id` to inspect graph-wide changes, then verify and commit.
4. If `ok` is false, the draft is unchanged. Read `conflict_details`.
   For an expression conflict, look up its `id` and `expression_id` with
   `snapshot` set to the returned `base`. Compare that with `source_commit`
   and the draft. A removed site may only exist in the base. Choose a
   resolution explicitly before retrying or staging the desired edits.

The [two-session example](../examples/semantic_merge.py) shows a moved
factor and an edit to its value. Repeated merges account for previously
integrated source commits. Ambiguous moves, incompatible scope changes
and competing edits to one site need review. See
[RFC 0042](rfcs/0042-expression-identities.md) for the full rules.

### Locate a runtime failure

A failed `graph.execute` and a test guard diagnostic identify the failing
`node` even if it is a callee. Select that UUID at the same snapshot with
`graph.expressions` and the reported `location.path`. A standalone executable
reports a compact `site` instead. For example, a division guard at the root
of a function has site 1.

```json
{"op":"graph.expressions","args":{
  "id":"<failing UUID>","snapshot":3,"site":1,"depth":0,"verbose":true
}}
```

For a solver witness, inspect `details.counterexample.node` and
`details.counterexample.location`. Use `graph.query` for a contract's
`requires`, `ensures` or `invariant`. The path is relative to that field.
For an abstract model inspect `phase`, `index` and `state` when present.
Replaying its arguments may never reach the hypothetical checkpoint. Use the
original test node for a sampled predicate. See [guard sites](rfcs/0022-guard-sites.md).

### Extract a helper

Use `graph.extract` with `preview: true` to validate a proposed helper and
replacement call in a fork of the current draft. Inspect its `interface`,
`effects`, ordered `arguments`, `depth_bound` and `contracts_to_review`.
Run the request again with the preview's `helper.id` as `helper_id` and omit
`preview` to stage it. The draft must still contain the reviewed `if_revision`.
Check the resulting `snapshot` digest against the preview if the draft may
have changed. Add tests and specifications in the same transaction. An
existing caller contract needs a review of its assumption list. Publication
continues to require the configured policy. See [the telemetry example](telemetry.md)
and [extraction rules](rfcs/0019-function-extraction.md).

### Find the previous revision

```sh
echo '{"id":"10000000-0000-4000-8000-000000000001","limit":5}' | \
  build/dev/graphc call "$work/program.sqlite" graph.history
```

With an `id`, each item contains a `commit` number and `changes` drawn from
`added`, `removed`, `revision`, `metadata` and `expression_ids`. A change to
the assignment alone leaves the revision unchanged. The item includes `previous` and
`revision` digests when the old and new bindings respectively exist. A name edit
can leave both digests identical. A removal remains discoverable even if the
current view no longer contains that UUID. Read an old binding with `graph.query`
using its historical `commit` number as the `snapshot` argument. For another page
use the first reply's `head` as `snapshot` and `next` as `offset`.

## Focused verification

Use `graph.evidence` before deciding what to inspect. A function ID selects attached
tests, contracts and proof requests for those contracts. An obligation ID selects
just that obligation. The page lists evidence matching the exact view and launch
environment. A miss returns `not_evaluated`. When a previous snapshot has matching
evidence and the requested one does not, the entry is `stale` with its earlier key.
Drafts use their base for comparison by default. This is a cache-only operation.
It cannot recover non-reusable timeouts or unknown observations.

Use `graph.verify` with the same `id` to resolve that subset, including necessary
dependencies. A scoped response identifies its `target` and omits the snapshot
policy. The `verified` flag in scoped counterexample responses also applies only to
the target. A successful scoped check does not authorize publication. `graph.commit`
always checks the entire snapshot under the configured launch policy.

A [declarative policy](rfcs/0027-evidence-policies.md) is read once by the
trusted launcher. Inspect `graph.requirements` and compare `policy_digest` with
the one returned by `graph.begin` and `graph.commit`. A tool request cannot
load a policy file or override a custom launch policy. If a `pin_mismatch`
occurs, use the diagnostic UUID and `expected` revision to locate the
reviewed test or contract. A new passing example cannot replace it.

Use `graph.component` with a `module` UUID to preview the
[closed projection](rfcs/0025-components.md). Pass the same `module` to
`graph.verify` for policy checks within the component. The scoped report's
`snapshot` matches the preview's `component` digest. `source_snapshot`
identifies the enclosing graph. File operations and signing are available
only through trusted operator interfaces.

### Inspect a contract formula

Call `graph.smt` with a contract or proof `id` to get assumption UUIDs and
the digest, byte length and required answer for each part. Set `part` to
`domain` or `violation` to read up to 32 KiB of ASCII SMT-LIB. Pass `next` as
`offset` to continue. Pin the snapshot or unchanged draft across calls.
The response gives the contract's formulas under its assumptions. Rendering
performs no solver checks. Resolve assumptions before interpreting a caller's
result. A CLI [replay bundle](rfcs/0021-smt-replay.md) includes the closure
and rejects recursive assumptions. Use `graph.explain` with the contract UUID
and `query: "smt"` to inspect a cached translation.

### Explain a cache decision

```sh
echo '{"id":"10000000-0000-4000-8000-000000000001","query":"compile","verbose":true}' | \
  build/dev/graphc call "$work/program.sqlite" graph.explain
```

By default a function selects `compile` and an obligation selects its verification
query. A function can also select `type_check`, `mlir`, `llvm_ir` or `reproduce`.
A shared type selects `type_layout`.
The result has a `cache_status` of `current`, `stale` or `absent` for this exact
identity. A different target, query version or environment can yield `absent`.
Use `verbose` to see the implementation version, environment, expected read
values and local execution duration where available.

For `stale`, the reported output and dependency list belong to a prior observation.
Use `first_unmatched` as a zero-based offset. If that entry is a child query, ask
`graph.explain` for the indicated `id` and `query` in the same view. An unresolved
child can later re-establish the same output. Subsequent reads remain `unchecked`.
An imported entry includes the signing `worker` pin. Local entries can depend on
imported ones. For a test or proof, consult `graph.evidence` to distinguish a
current failure from a current success. None of these inspections executes
query bodies. `current` describes a matching dependency trace. The agent
can inspect evidence without fetching intermediate objects or test fixtures.
A direct request for data, execution or cache export checks the bytes it uses.
With `verbose`, inspection reports per-query `blob_reads` and `fingerprint_hits`.

Batch edits, merges and CLI `apply` report `staging_stats` for the type queries
run while staging. On `apply`, `stats` covers the separate publication check.
Individual edit replies stay compact. Predicate and literal validation done by
the authoring API is outside the query counters.

## Parallel evaluation

The CLI and MCP launch option `--jobs N` permits 1–16 workers. The usual
default is one. Plain `graphc init` uses four when installing the standard
library. On a constrained host, use `graphc init --jobs 1` or
`graphc init --jobs 2` to limit contention during time-bounded proofs.
The option applies to multi-unit compilation and to verification, including
the publication gate. For example, run `graphc verify DB --jobs 4 --verbose`. This setting has no
effect on program semantics. Control it in the parent process to bound concurrency.
The server continues to read requests serially. A [task group](#run-a-task-group)
has its own `workers` setting in the graph for runtime concurrency.

Unpaired UTF-16 surrogates in JSON escapes are rejected, including in keys.
Access to change a protected specification also controls removing, rewriting or moving
existing inline assertions. A diff flags the retired predicate and control context
even when an edit adds another assertion.

## Test suites

Each `graph.add_test` creates one protected test. Choose these fields by suite.

| Suite | Fields | Check |
| --- | --- | --- |
| `unit` (default) | `args`, `expected` | One typed example |
| `integration` | `args`, `expected` | One example on a function with a call edge to another function |
| `property` | `seed`, `cases`, `predicate` | Boolean postcondition over generated inputs and native results |
| `fuzz` | `seed`, `cases` | Return without guard failures on generated inputs |

Generated tests accept a signed i64 seed and 1–256 cases. Use `graph.counterexamples`
to obtain failing arguments, then `graph.execute` to replay them. See
[the sampling rules](rfcs/0010-sampled-tests.md) and [the example](../examples/sampled.json).

`graph.verify` with `policy: "release"` checks integration and object reproducibility. Use verbose results
to inspect the evidence keys. See [release semantics](rfcs/0009-release.md).

### CPU performance with ordinary MCP calls

Start the server once with `graph-mcp --db graph.sqlite -O3` for portable CPU
optimization or `-Ohost` for a binary restricted to the current CPU features.
Keep the same profile when testing and exporting. Use `graph.describe` with
`topic: "policy"` to check `runtime_profile` and `cpu`. Existing edit, verification,
compile and execution calls automatically use that CPU profile. No graph hints
are required. The default and `-O2` retain independent compilation of ordinary
functions. A strict translation policy may reject unsupported optimized code.
Do not bypass that policy.

Ordinary fixed-size integer results are eligible for automatic SIMD packing
in these optimized profiles. Ask `graph.compile` for one function with
`emit="simd"` to see the CPU, vector width limit, packed lanes, number of
groups and optimized vector IR counts. Compare `object` with the normal
compile digest. This inspection compiles independently on a cache miss.
It does not run code or authorize an executable. A fallback leaves LLVM
free to perform its usual optimizations. Use `graph.profile` on representative
inputs for actual latency. See [RFC 0181](rfcs/0181-automatic-frame-simd.md).

For a pure function with two or more direct example tests, call `graph.tune`
with its `id` alone. It uses up to 64 examples in two batches and reports
`test_examples`. Treat these as samples. Supply representative workload
windows for deployment decisions. Review any proposed changes before using
the ordinary transaction flow. After adopting a proposal, pin the current
manifest revision in `request.if_revision` for the next cycle. See
[RFC 0155](rfcs/0155-runtime-profiles.md).
