# Discover and compose standard library capabilities

Use these commands from the repository root with a [development build](../README.md)
and `jq`. The same `stdlib.*` methods are available from `graph-mcp` and
`graphc session`. All examples use local packages. No provider is needed for
discovery or the numerical example.

## Install into an empty graph

For a new project, run `graphc init` once at its root. Start the registered
`graph-mcp` server from the project or a subdirectory. It discovers the graph
and local package catalog together. See [project discovery](agents.md#project-discovery).
The following CLI walkthrough uses a temporary project so it leaves your
application untouched.

```sh
cli=build/dev/graphc
work=$(mktemp -d)
"$cli" init "$work" --jobs 3 | jq -e '.verification | {ok,obligations}'
db="$work/.graphc/graph.sqlite"
"$cli" call "$db" graph.describe --args '{"topic":"stdlib"}' | jq .example
```

Initialization imports every standard package directly. For a smaller set
use a [custom manifest](stdlib.md#build-and-inspect). Only public functions
in direct dependencies and locally registered functions can be selected.
A release lock determines what is installed. A resolution determines which
specific implementations and evidence a program uses.

The eleven selected 3.0.0 releases expose 157 implementations. Their 609
obligations comprise 545 worker test suites and 64 formal contracts. GraphC also
checks seven generic declarations. Every package exports a
proved law. For example, `std.time.after` depends on the public
`std.math.checked_add` theorem. Its time-domain contract and proof inputs
remain inspectable through `stdlib.get_evidence` with `verbose: true`.

For a decoder that reports malformed input, search for `checked hexadecimal decoder`
or request the [`encoding.hex_decode_checked` capability](stdlib.md#decode-untrusted-hex-text).

## Inspect proof coverage

```sh
"$cli" call "$db" stdlib.coverage --args '{"request":{"gap":"proof"},"limit":5}' \
  | jq '{counts,packages,examples:[.items[].name]}'
```

Set `request.root` to an entry UUID to audit its statically reachable
package exports. Inspect `contracts` on a row for statements, assumptions
and evidence keys. A default scan runs no tests and makes no solver
queries. To verify the selected statements, use `request.verify`.
A contract can establish a single bound or one direction of an implication.
Inspect the property before relying on it. See [RFC 0113](rfcs/0113-proof-coverage.md).

## Find an ordered permutation

```sh
"$cli" call "$db" stdlib.search --args '{
  "text":"transform an unordered collection into an ordered permutation","limit":1
}' | jq .items
"$cli" call "$db" stdlib.find --args '{
  "input":{"array":"i32","length":3},"output":{"array":"i32","length":3},
  "ensures":["sorted","permutation"],"effects":"pure",
  "constraints":{"stable":true,"allocations":0},"verbose":true
}' > "$work/sort.json"
jq -e '.items[] | {id,key,strategy,contract:.checks.contract.status,allocations:.resources.allocations}' \
  "$work/sort.json"
impl=$(jq -er '.items[0].id' "$work/sort.json")
"$cli" call "$db" stdlib.get_evidence --args "{\"id\":\"$impl\"}" \
  | jq '.items[0].records[] | {obligation,method,status,key}'
```

The search returns short lexical hints with no proof authority. The typed
request asks for order, permutation, stability and no graph arena allocations.
The formal solver checks three-element `i32` or `i64` arrays, and arrays of
three `{"record":{"key":"i32","tag":"i32"}}` rows ordered by key.
Try replacing both array types with the row array to make equal-key order
observable. Remove `stable` to admit the exchange strategy as well. The
dynamic vector sort has tests and no such general proof.

Use `stdlib.check_compatibility` to see reasons. A result can be
`compatible`, `incompatible`, `conditional` (requires another assumption)
or `unknown`. Only the first is selectable. A compatibility judgment covers
the requirements actually supplied. Provide `ensures` or `properties` to
require functional correctness. A typed connection alone says nothing
about the intended value. A test pass covers its fixture only.

For a network example, the [server author](../examples/web_server.py)
reads the service entry type and requests a pure function from a handle
and timeout to an exact send record. The result must preserve the handle,
set the send tag, carry the specified timeout and set the unused limit
to zero. Only `net.send` satisfies that request for 5,000 ms. Changing
the requested timeout to zero excludes it. This proof covers the
constructor. The [supervisor](rfcs/0057-tcp-services.md) checks the
handle and launcher grant when dispatching the action.

`compatibility_scope: "structural"` covers the interface and requested
constraints. `checks.domain` can establish an input restriction even when
the requested operation has no formal result. `checks.contract` records a
proved statement and the implication used for a functional match.

## Specialize and pin a program

Here the formal requirement is a four-element sum with modular signed
32-bit arithmetic. GraphC checks the selected implementation, constructs a
call wrapper, proves the wrapper contract using existing summaries and tests
a concrete case. The new bindings stay on a private fork until application.
Review the changes and outstanding obligations before authorizing them.

```sh
"$cli" call "$db" stdlib.specialize --policy tested --args '{
  "request":{
    "input":{"array":"i32","length":4},"output":"i32","effects":[],
    "properties":["modular_sum"],"constraints":{"numeric":"i32_modular","allocations":0},
    "evidence":["formal_proof","unit","target_validation"],
    "test":{"args":[[1,2,3,4]],"expected":10}
  }
}' > "$work/plan.json"
jq -e '{status,entry,obligations,steps:[.steps[].strategy]}' "$work/plan.json"
jq -e 'select(.status=="compatible" and .obligations==[]) | {changes}' \
  "$work/plan.json" > "$work/batch.json"
"$cli" preview "$db" --policy tested --allow-spec-changes < "$work/batch.json" > "$work/review.json"
review=$(jq -er '.review' "$work/review.json")
jq --arg digest "$review" '. + {if_review:$digest}' "$work/batch.json" \
  | "$cli" apply "$db" --policy tested --allow-spec-changes | jq -e .ok
```

Reuse the pinned decision in a new process. Pass the original policy and
target. A stale selection fails closed. Reoptimization requires a new
request and review.

```sh
entry=$(jq -er '.entry' "$work/plan.json")
jq '{request:{resolution:(.resolution|{id,revision})}}' "$work/plan.json" > "$work/pin.json"
"$cli" call "$db" stdlib.specialize --policy tested < "$work/pin.json" | jq -e .replayed
"$cli" build "$db" --policy tested --root "$entry" | jq '{resolutions,stats}'
"$cli" call "$db" graph.execute --policy tested --args "{\"id\":\"$entry\",\"args\":[[1,2,3,4]]}" \
  | jq -e '.result==10'
```

With `build --out` or `build --library`, entries with selections also
produce `resolutions.jsonl`. Each line contains the ID, revision and complete
manifest of one resolution. Supply a line as `request.resolution` against
the corresponding graph. The compact `manifest.jsonl` header lists the
capability, specification revision, subject and implementation for every
selected step.

For cross-compilation, try `"target":"x86_64"` or `"target":"arm64"`,
remove the wrapper test and request `formal_proof` and `target_validation`
only. Object emission validates lowering for the selected triple. A foreign
object has no runtime test evidence from this machine. Use `graph.compile`
with the selected `triple` on a draft to inspect the result without
publishing or running it.

## Compose a file reader

This historical example uses the 2.x owner-returning reader. Install
its manifest into a separate store and grant its matching provider read
access to one file. For new applications, use the [checked 3.x file
interfaces](stdlib.md#files-and-time) or the [verified input page
composition](#prove-a-multi-input-program) below.

```sh
legacy_db="$work/reader.sqlite"
"$cli" package install "$legacy_db" --packages "$work/.graphc/sources.json" \
  --manifest examples/stdlib/all.json --policy tested --allow-spec-changes --jobs 3
printf '%s\n' '{"name":"Ada","id":7}' > "$work/user.json"
python3 examples/stdlib/provider.py --legacy --read "$work/user.json" > "$work/grants.json"
cat > "$work/reader.json" <<'JSON'
{
  "request": {
    "params": ["i64", "i64"],
    "requires": ["and", ["eq", ["arg", 0], 0], ["eq", ["arg", 1], 256]],
    "output": {"record": {"id": "i64", "name": "string"}},
    "effects": ["filesystem.read", "process.spawn", "memory.read", "memory.write", "heap.allocate"],
    "required_effects": ["filesystem.read"],
    "external": "live",
    "trust_external": true
  }
}
JSON
"$cli" call "$legacy_db" stdlib.compose --policy tested --capabilities "$work/grants.json" \
  < "$work/reader.json" | jq '{status,steps:[.steps[].key],obligations}'
```

The input words are a byte offset and count. The planner finds four
existing functions. They read bytes, check UTF-8, parse a document and
validate the closed user schema. Each field must occur exactly once, in
either order. The plan reports immutable borrows and ownership transfers.
It also records the outstanding provider assumptions, shared memory budget
and lack of an end-to-end theorem. No new algorithm body is generated.
Under `--policy tested` a proposed wrapper also needs a unit test. The
demonstration attaches one using a captured recording before committing.

The following MCP client applies the reviewed call graph to a draft and
executes it once in the worker. Use an independently specified expected
result for the test. Then close the live session and execute the committed
program with only the recording.

```sh
PYTHONPATH=examples python3 - "$legacy_db" "$work" <<'PY'
import json
import sys
from pathlib import Path
from agent import Client

db, work = Path(sys.argv[1]), Path(sys.argv[2])
args = ("build/dev/graph-mcp", db, "--structured-only", "--policy", "tested")
with Client(*args, "--allow-spec-changes", "--capabilities", work / "grants.json") as client:
    call = client.call
    tx = call("begin")["tx"]
    plan = call("stdlib.compose", tx=tx, **json.loads((work / "reader.json").read_text()))
    assert plan["status"] == "compatible"
    preview = call("preview", tx=tx, changes=plan["changes"])
    call("batch", tx=tx, changes=plan["changes"], if_review=preview["review"])
    entry, inputs = plan["entry"], [0, 256]
    live = call("execute", tx=tx, id=entry, args=inputs, live=True)
    expected = {"id": 7, "name": "Ada"}
    assert live["result"] == expected
    call("add_test", tx=tx, subject=entry, args=inputs, expected=expected, replay=live["replay"])
    committed = call("commit", tx=tx)
    assert committed["ok"]

with Client(*args) as offline:
    reply = offline.call("execute", id=entry, args=inputs, replay=live["replay"])
    assert reply["result"] == expected and reply["external"]["mode"] == "replay"
    print(reply["result"])
PY
```

This example checks the input domain for offset zero and a requested
count of 256. Without `requires`, GraphC can suggest a `conditional`
plan with an explicit range obligation. That plan pins the additional
precondition in its manifest. Supplying `requires: true` explicitly
asks for every offset and count, so this bounded reader cannot satisfy
the request. A restriction on the arguments does not prove that the file
exists or contains any particular bytes.

The site requirement limits the search to programs containing a file read.
No site implies that a particular execution will reach it. Live execution
requires a compatible grant and explicit opt-in. To run on a recording only,
choose `"external":"replay"` and supply the recording to `graph.execute`.
The provider can have effects that GraphC cannot verify. Issuing a request
does not authorize any host service.

Run [the demonstration](../tests/Integration/semantic_library.py) to exercise
this program with live input, malformed data and offline replay. It also
runs a separate two-stage program with a proved implication at its
connection and a proved overall result.

```sh
python3 tests/Integration/semantic_library.py --bin build/dev
```

## Compose a native package

The [SQLite example](../README.md#link-a-native-package) includes four
discoverable operations with replay tests. Find an operation with no inputs
that returns a resource. Wire the same handle into a write, read and close.
Return the read value after cleanup with `result_step`.
The following queries need no package, operation or implementation names.

```sh
work=$(mktemp -d)
python3 examples/native_sqlite/build.py --bin build/dev "$work/sql"
db="$work/sql/app.sqlite"
build/dev/graphc call "$db" stdlib.find <<'JSON'
{"params":[],"output":{"record":{"generation":"u64","nonce":"u64"}},
 "external":"native","trust_external":true,"evidence":["unit"]}
JSON
build/dev/graphc call "$db" stdlib.compose --policy tested <<'JSON'
{"request":{
  "params":["i64"],"output":{"ok":"i64","error":{"enum":["missing"]}},"result_step":2,
  "external":"native","trust_external":true,"evidence":["unit"],
  "steps":[
    {"args":[],"output":{"record":{"generation":"u64","nonce":"u64"}}},
    {"args":[["step",0],["literal","i64",7],["arg",0]],"output":"bool"},
    {"args":[["step",0],["literal","i64",7]]},
    {"args":[["step",0]],"output":"bool"}
  ]
}}
JSON
```

Read `steps`, `resolution.manifest.steps` and `obligations`. Each step
pins unit evidence. The plan checks handle provenance and liveness but
leaves the live behavior and operator link explicit. The schedule runs
the release even on a missing row. It flags the unused write and close
statuses as `unused_external_result`. The [authored command](../examples/native_sqlite/build.py)
also checks those statuses. To build this plan under the tested policy,
stage its `changes` with a wrapper test and a recording of all four
calls. Grant exactly the four operations on the new
entry at link and launch. The [integration test](../tests/Integration/native_bindings.py)
walks through this process and checks a fresh build against a warm build.

For packages with [declared resource protocols](rfcs/0068-resource-lifetimes.md), include
all cleanup in the schedule or select a helper that owns the complete
scope. A successful native plan reports `package_resources_checked`.
Read `native_ownership` obligations for a rejected transition, leaked
ticket or use after release. GraphC [checks the generated wrapper](rfcs/0070-native-composition-lifetimes.md)
again on resolution replay and checks the operator's resource ceiling
at link.

For a native contract that requires host paths, read the labels in
`checks.external.options` and the `operator_link_required` obligations.
Only the launcher supplies path values. Discover [transport packages](rfcs/0061-service-transports.md)
through `graph.packages`. The listener owns their live resources.
Exported graph helpers for inspecting protocol metadata remain discoverable
through `stdlib.find` independently of the transport grant.

`trust_external` acknowledges assumptions during planning. Only the
operator can pin an adapter object, and the launcher must separately
grant the calls. `external:"replay"` lets agents check a recording
without granting any live execution. A replay-only resolution cannot
be linked as native. See [RFC 0060](rfcs/0060-native-package-bindings.md).

### Generate error handling and cleanup

For a Result-valued plan, supply the application obligation document as
`request.recovery`. Select a cleanup operation with `defer` on its
acquisition. Declare the success value for an integer status with
`expect` or map a Boolean failure with `error`. Result steps expose the
checked success payload to later calls. The planner propagates the
first failure and attempts each registered cleanup once on normal exits.
Inspect `semantic_obligations` and the separate trust, proof and link
requirements. See [RFC 0078](rfcs/0078-checked-composition.md).

With the sibling GraphPkg workspace built, run the [Rally query](../examples/rally_query.py)
in a temporary checked project. It uses the service's SQLite policy and
seven replay cases. The second command also trusts the local adapter
approved for Rally and runs a standalone binary against a private database.

```sh
python3 examples/rally_query.py
python3 examples/rally_query.py --live
```

The live example records both player scores and a missing row, deletes
the fixture database, then replays all three queries. A separate
[pure task group](../examples/rally_margin) consumes only the returned
values. It proves a bound on the margin using a projection of the score
validator's contract. The SQLite calls still rely on the approved
adapter and the recorded scenarios. Run the package build and live
example sequentially because both may need the workspace lock.

## Prove a multi-input program

The [ID file example](../examples/stdlib/verified.py) specifies four calls
by their types and connections. It reads a file from the immutable input
snapshot, decodes a bounded ASCII window, parses an ID and checks it against
two caller-supplied bounds. The schema accepts exactly `{"id":N}` with
one to three decimal digits, no leading zero except 0, and no whitespace.
Syntax errors return `{"error":1}`. An ID outside the inclusive bounds
returns `{"error":2}`. The input stage reports `{"error":3}` for snapshots
longer than ten bytes. For shorter snapshots or ones of exactly ten bytes,
the decoder reports `{"error":4}` if any byte is non-ASCII. Recovery
propagates the first failed stage. The wrapper theorem covers every possible
snapshot and pair of bounds. File access is the caller's responsibility.

Use the 3.x installation from the first section. If a separate native
package demonstration changed `work` or `db`, initialize a fresh project first.

```sh
python3 examples/stdlib/verified.py | "$cli" call "$db" stdlib.compose \
  --policy tested > "$work/id-plan.json"
jq -e 'select(.status=="compatible" and .obligations==[]) | {changes}' \
  "$work/id-plan.json" > "$work/id-batch.json"
"$cli" preview "$db" --allow-spec-changes --policy tested \
  < "$work/id-batch.json" > "$work/id-review.json"
jq --arg review "$(jq -er .review "$work/id-review.json")" '. + {if_review:$review}' \
  "$work/id-batch.json" | "$cli" apply "$db" --allow-spec-changes --policy tested | jq -e .ok
printf '%s' '{"id":108}' > "$work/id.json"
"$cli" run "$db" --root "$(jq -er .entry "$work/id-plan.json")" \
  --policy tested --stdin -- 100 200 < "$work/id.json" | jq .result
```

For your own program use `request.steps` with one to eight calls.
By default the entry returns the final result. Set [`request.result_step`](rfcs/0075-scheduled-results.md)
to a zero-based index to keep an earlier result across later calls.
`args` can contain `["arg",i]`, `["step",i]`, `["field",source,name]`
or `["literal",type,value]`. A shared result is evaluated once. Use
`when` with a Boolean source and `otherwise` with a fallback of the
result type to guard a call. The verifier checks each reached call in
the context of the whole graph. You can also omit the wiring and use an
equality with a binary expression in `ensures`. The planner tries to
resolve its subexpressions to proved capabilities.

Check `compatibility_scope` on the plan or its pinned replay. `structural`
means the wrapper has no theorem. `safety` proves the calls and guards
are safe under the entry assumptions. In both cases the plan leaves
`end_to_end_behavior_unproved`. For `checked_contract`, inspect the exact
postcondition you requested. For example, proving a lower bound alone
still allows many different return values.

Inspect `domain` and `obligations` even when replay returns `compatible`.
For example, the same approved calls may still depend on a particular
input size, memory budget or external provider. The response includes
these restrictions even if you supply only the manifest ID and revision.
`wrapper_test_required` means the wrapper lacks a unit fixture required
by policy. Use `stdlib.get_evidence` on the entry to see actual results.

See [RFC 0052](rfcs/0052-verified-dataflow.md) for proof scope and replay.

## Instantiate a generic operation

Install `std.collections` and `std.math` 2.3 or later as direct
dependencies. Request concrete input types to infer parameters. The sort
below reuses a proof over a signed 64-bit representative for unsigned
8-bit values. The last request uses formal predicates to select three
specializations. The wrapper proves that the result lies between the two
limits regardless of their order.

```sh
"$cli" call "$db" stdlib.get_generics --args '{}' \
  | jq '.items[] | {id,key,parameters,interface,status}'
"$cli" call "$db" stdlib.find --args '{
  "input":{"array":"u8","length":3},"output":{"array":"u8","length":3},
  "properties":["sorted","permutation","stable"],"effects":"pure"
}' | jq -e '.items[0] | {key,instance,proof:.checks.contract.theorem}'
python3 examples/stdlib/interval.py | "$cli" call "$db" stdlib.compose \
  --policy tested > "$work/interval.json"
jq -e 'select(.status=="compatible" and .obligations==[]) |
  {entry,instantiations,steps:[.steps[].key]}' "$work/interval.json"
```

An `instance` identifies the family and its bindings. For example, to
choose an instance directly, give `stdlib.specialize` the `generic`
UUID from `stdlib.get_generics` and `bindings:{"T":"u32","N":4}` for
`collection.get_or`. The size interval is 1–60 subject to signature limits.
The family proof applies to every admissible length. Unit tests and target
objects belong to each concrete instance.

`prospective_subjects` identifies temporary candidates. Review and apply
the `changes` from specialization or composition to add the selected
subjects to the graph. Use their returned `resolution` for replay. To
propose a family for a registered local implementation, pass its `id` and
a `declaration` containing `version`, `parameters`, `interface` and
`example` to `stdlib.generalize`. See [RFC 0053](rfcs/0053-semantic-generics.md)
for supported operations, proof transfer and publication requirements.

## Check a program's resource bounds

The [two-word example](../examples/stdlib/bounds.py) requires a buffered
big-endian writer at each of two call sites. Its theorem checks all four
output bytes, a peak of 50 arena bytes and no retained storage when the
entry returns. The calls use the same arena sequentially. The graph
allocates twice. Both the theorem and the static analysis are pinned.

```sh
python3 examples/stdlib/bounds.py | "$cli" call "$db" stdlib.compose \
  --policy tested > "$work/words.json"
jq -e 'select(.status=="compatible" and .obligations==[]) |
  {entry,resources,proof:.evidence[0].status,pin:.resolution.manifest.bounds}' "$work/words.json"
"$cli" call "$db" stdlib.select_implementation --args '{
  "input":{"vector":"i64"},"output":{"vector":"i64"},
  "sizes":{"arguments":[20]},"memory_bytes":208,
  "constraints":{"complexity":"n_log_n","comparisons":240,
                 "allocations":1,"maximum_auxiliary_memory":208},
  "evidence":["memory_analysis","complexity_analysis"]
}' | jq -e '.selected | select(.!=null) | {id,strategy,resources}'
```

The second request admits vectors of up to 20 elements. Heapsort needs
one 48-byte descriptor and at most 160 bytes of slots at argument import.
Its comparison bound is 240. A specialized entry that checks the input
length needs one more comparison. Allow 241 for that wrapper.

`sizes.arguments` uses `null` for unrestricted positions, an inclusive
length for a flat collection or an upper bound on a nonnegative `i64`.
Use `sizes.input_bytes` for an immutable input snapshot. The generated
entry checks these limits after import. A bound applies only to admitted
inputs. Use `memory_bytes` to describe the available arena and
`constraints.auxiliary_memory` to cap consumption. When executing a
reviewed plan through `graph.execute`, set `memory_bytes` on that call
to exercise its budget without changing the verifier's other fixtures.

`stdlib.estimate_resources` accepts the UUID of an implementation or local
entry. Use `stdlib.get_evidence` with the same `id` and `sizes` for the
query record. A committed wrapper defaults to its pinned sizes.
Step constraints on `request.steps[i]` cover that callee body with the
actual argument bounds, including any nested calls. Inspect
`steps[i].call_resources`. Top-level limits cover the whole wrapper,
including argument import, guards and storage still held from earlier
calls. Unsatisfied limits block the plan even if its fixture passes.

The counts describe the GraphC work model. An upper bound on graph
steps does not establish a deadline. See [RFC 0055](rfcs/0055-composable-bounds.md)
for the model, unknowns, proof scope and replay.

## Query reference

Use `graphc tools stdlib.find` for the top-level schema. Place
method-specific arguments under `request`. Use `requests` for up to eight
independent requests against one view. Choose a `branch`, `tx` or `snapshot`.
Use `limit` and `offset` for pages and pass the returned `next` as the next
offset. Keep the same snapshot between pages. Set `verbose` to inspect
environment details, costs, exclusions and per-query reuse.

| Methods | Purpose |
| --- | --- |
| `stdlib.search`, `stdlib.describe` | Retrieve short descriptions or use `verbose` to inspect the five records and their revisions. |
| `stdlib.find`, `stdlib.get_implementations` | Filter for eligible implementations or inspect individual alternatives with reasons. |
| `stdlib.coverage` | Count declared contracts, reusable proofs, tests and trust boundaries by export. |
| `stdlib.get_generics`, `stdlib.generalize` | Inspect checked parametric declarations or propose one for a verified local implementation. |
| `stdlib.get_contract`, `stdlib.get_assumptions` | Inspect typed formulas, domain restrictions, effects, grants and external assumptions. |
| `stdlib.get_evidence` | Read cached tests and proofs, optionally for one `obligation`. Set `verify` to check missing evidence. |
| `stdlib.get_counterexamples` | Recheck stored challenges or test proposed `requires` and `ensures` on a private fork. Set `retain` to propose recording a refuted law. |
| `stdlib.check_compatibility`, `stdlib.compare_implementations` | Check requested laws or compare `ids:[before,after]` in both directions. Use `from` for a prior commit number. |
| `stdlib.select_implementation`, `stdlib.explain_selection` | Select under mandatory requirements or inspect the ranking and reasons. A null `selected` means the request is unresolved. |
| `stdlib.estimate_resources` | Separate bounds, static counts, author estimates, worker observations and unknowns. |
| `stdlib.specialize`, `stdlib.compose` | Request a direct instance, replay `resolution:{id,revision}`, or search for a bounded sequential composition. |
| `stdlib.find_missing_capabilities`, `stdlib.propose` | Identify gaps and repeated typed templates. Verify an existing local function before proposing registration. |

An `id` can be any of the five graph UUIDs, a subject or an ordinary
obligation. A `capability` may also be a key. The implementation `id`
selects a specific algorithm. Its `subject` is the callable function UUID.
A revision pins immutable content. A verification `key` identifies the
obligation in its checked environment. The `artifact` digest addresses its
result. An implementation revision alone cannot substitute for these pins.

For example, query `stdlib.get_counterexamples` with a unique `id` and
`"ensures":["eq",["result"],["arg",0]],"retain":true` to challenge
whether a binary minimum always returns its first argument. A refutation
includes a concrete input. Review and apply the item's `changes` with
specification access to remember the question locally. The next agent
can query by subject or record UUID alone. `stdlib.describe` reports the
number of challenges. GraphC checks for current evidence before showing
the outcome, so a later implementation can invalidate the counterexample.

### Request fields

- Use `input` for one type or `params` for an ordered argument list. Bind
  type and size variables consistently, e.g.
  `{"array":{"var":"T","requires":"TotallyOrdered"},"length":"$N"}` and
  `{"array":"$T","length":"$N"}`. Bound values with `min` and `max`.
  Current instances are concrete graph functions.
- Supply typed [predicates](agents.md) in `requires` and `ensures`, or ask for
  named laws such as `sorted`, `permutation`, `length_preserved`, `stable`,
  `identity`, `positive`, `nonnegative`, `modular_sum` and `big_endian_u16`.
  The vocabulary is type-specific. Names compile to predicates. Unknown laws
  stay unresolved. Proof policies such as
  `{"ordering_correctness":"proven"}` also require the corresponding law.
- `effects` is an allowlist. `[]` and `"pure"` exclude observable effects.
  Use `required_effects` to require operation sites in the typed closure.
  `external` and `trust_external` do not grant permissions.
- Request `evidence` by method. Supported checks include `formal_proof`,
  `unit`, `property`, `type_check`, `effect_analysis`, `memory_analysis`,
  `complexity_analysis`, `execution_analysis` and `target_validation`.
  Use `resource_analysis` to require all modeled bounds.
- Hard `constraints` include `allocations`, `maximum_auxiliary_memory`
  (bytes), `temporary_memory`, `input_storage`, `comparisons`, `output_bytes`,
  `execution_steps`, `loop_iterations`, `calls`, `call_depth`, `complexity`,
  `memory_complexity`, `numeric`, `width_bits`, `precision_bits` and `rounding`.
  Use `constant`, `logarithmic`, `linear`, `n_log_n`, `quadratic`, `cubic` or
  `{"degree":2,"log_power":1}` for complexity limits.
  A `memory_bytes` assumption applies to a fresh entry only. Floating-point
  width does not imply an error bound. Unknown limits cannot be satisfied by
  measured samples. `objectives` such as `minimize_auxiliary_memory` and
  `minimize_latency` rank only eligible results. The latency proxy counts
  static graph operations.
- A plan accepts optional intermediate types in `via`, `depth` from 1 to 8,
  an explicit `entry` UUID and a wrapper `test`. Use `steps` for a
  dataflow schedule or `via` for a pipeline of unary continuations. Submit its
  `changes` to `graph.preview`, `graph.batch` and `graph.commit` under
  specification authority. Inspect `obligations` even when the requested
  structural connections are compatible.
- A proposal takes `subject` and `description` with `key` and `description`.
  Use `contract` and `tests` to select obligations, and `replace` for a
  preservation check against an existing implementation. The registration
  path checks unit evidence, the formal contract and the launch policy.
  It cannot publish packages or weaken a shared specification.

See [RFC 0051](rfcs/0051-semantic-library.md) for proof boundaries,
query dependencies, invalidation and resolution formats.
