# 0044 — Typed external calls and recorded I/O

Semantics 12 adds the `external` operation. Object ABI 7 and worker protocol 9
provide a synchronous channel to a supervisor. The operator controls which
host operations are available. Live execution is opt-in. Verification can
consume explicit recorded values and has no access to live grants.

## Declaring an operation

The [sensor example](../../examples/sensor.json) takes a sensor number, reads
degrees Celsius and returns degrees Fahrenheit.

```json
{
  "interface": {"params": ["u32"], "result": "f64"},
  "effects": [],
  "capabilities": {
    "sensors.temperature": {"params": ["u32"], "result": "f64"}
  },
  "body": ["add", ["mul", ["external", "sensors.temperature", ["arg", 0]], 1.8], 32.0]
}
```

Omit `capabilities` on a function with no external requirements. When present
it maps 1–32 distinct, case-sensitive names to call interfaces. Each name is
at most 127 ASCII characters, with one or more dot-separated
`[A-Za-z][A-Za-z0-9_]{0,62}` segments. There are no wildcard or prefix grants.
A descriptor has exactly `params` and `result`. It uses the
[ordinary value rules](0043-dynamic-values.md), including structural and
bounded dynamic values. Up to eight parameters occupy at most 64 slots in
total. The single result occupies at most 64 slots. Shared type references
in declarations create layout edges. The checker charges resolved
descriptors, including those of distinct direct callees, against its 4 MiB
budget.

The form `["external", name, ...arguments]` is legal in a function body.
The name occupies an attribute slot, so the first expression operand is at
path `/2`. Every argument must match its declared type. Integer literals
such as `42` have type `i64`. Use `["literal", "u32", 42]` for a constant
sensor number. Evaluate arguments once in source order. Only the selected
branch of `if` runs. An external call can have an observable effect even
when its result is discarded. Calls are forbidden in contracts, invariants
and sampled predicates.

Every caller declares at least the union of its callees' requirements, with
identical resolved types for each name. The existing sorted `effects` list
continues to describe immutable byte input and bounded byte output. A
function may require both those effects and external calls. A public export
pins the exact concrete `capabilities` table alongside `interface` and
`effects`. A declaration gives no authority to run an operation.

The effect, ABI and contract projections include the table. Editing an
existing declaration requires specification access. A change to a type
referenced only from a declaration still checks the referring function,
its direct callers and public bindings. Extraction propagates the subset of
operations required by the selected subtree and its callees. Three-way
merging rejects moves across potentially effectful code and conflicting
edits across declaration changes. Expression identity, source locations and
metadata remain independent of provider choices.

## Granting access

The launcher can load one regular UTF-8 JSON file of at most 1 MiB. A grant
for the example could use the following configuration. The example provider
has a `--grant` option to generate it with local absolute paths.

```json
{
  "format": "graphc.capabilities/1",
  "grants": {
    "sensors.temperature": {
      "interface": {"params": ["u32"], "result": "f64"},
      "command": ["/usr/bin/python3", "-I", "/opt/graphc/sensor_provider.py", "/data/readings.json"],
      "max_calls": 8,
      "timeout_ms": 2000
    }
  }
}
```

The document and every grant have exactly the fields shown. Supply 1–32
grants. A command has an absolute executable and up to 31 fixed arguments.
Each string is at most 4096 bytes without embedded NUL. The interface must
be concrete. All declarations of the selected entry must have exact matches
before live execution begins, even if some branches will never run. Extra
grants are inaccessible to that entry.

| Surface | Live I/O | Deterministic replay |
| --- | --- | --- |
| `graphc run` | `--capabilities FILE`, optionally `--record NEW_FILE` | `--replay FILE` |
| `graphc call`, `graphc session`, `graph-mcp` | Set `--capabilities FILE` at launch and `"live":true` on `graph.execute` | Pass `replay` to `graph.execute`, even in a session with grants |
| C++ | Supply `ExternalCalls` with a parsed `CapabilityGrants` to a direct `Runner` invocation on an `Engine` | Pass the recording to a direct invocation or a query `Context` |
| Tests, verification, publication | Never | Test payload must include `replay` for an external subject |

A missing mode for an external function yields `capability_denied`. Live
and replay are mutually exclusive. Both are rejected on functions without
external requirements. The C++ session option `grants` belongs to the
trusted launcher. Neither the query engine's test callback nor the worker
receives it. `graph.describe` with topic `capabilities` reports the granted
interfaces and budgets. Commands stay private to the supervisor.

A grant authorizes **any client of that session** able to execute a matching
function, including draft functions. An operator must decide whether that
client may send arbitrary typed values to each provider and see its replies.
Use separate sessions or a restricted tool selection as appropriate. The
permission to edit specifications is independent of permission to perform I/O.

An embedding application can link the installed CMake targets
`GraphC::Runtime` and `GraphC::Wire`, with the path to `GraphC::runner`
supplied by the launcher. Keep the grants and any recording storage alive
for the duration of the invocation. For example, given an initialized
`Runner`, registered compiler, sensor function and trusted configuration
bytes, a direct caller can make one live read and replay it.

```cpp
auto grants = CapabilityGrants::parse(parseJSON(configuration));
Value recording;
auto live = runner.execute(engine, id, {42}, nullptr, nullptr, nullptr, nullptr,
                           {.live = &grants, .recording = &recording});
auto replayed = runner.execute(engine, id, {42}, nullptr, nullptr, nullptr, nullptr,
                               {.replay = &recording});
```

The four optional arguments before the call mode select object capture,
input bytes, output capture and verified object pins. The `Context` overload
accepts only a recording.

## Provider contract and failure behavior

Each actual call starts a separate trusted process using `posix_spawn`.
The supervisor supplies the configured argv directly, with an empty
environment, standard error directed to `/dev/null`, and a private stream
on standard input and output. It closes other descriptors in the child.
The supervisor sends a single JSON request, a newline and EOF.

```json
{"name":"sensors.temperature","args":[42]}
```

The provider writes one JSON object with a single typed result and exits
successfully.

```json
{"result":20.0}
```

Values cross this interface in the canonical form obtained by expanding
typed slots. The supervisor validates the reply and converts it to the
declared slot representation before resuming the worker. Use an ordinary
GraphC `{"ok":T,"error":E}` result type for recoverable domain errors.

Each request and reply is bounded to 64 KiB. Each grant limits dispatches
to `max_calls` in 1–256 per invocation, shared across all cases and callees.
The batch limit is 256 calls across all names. Each provider has 1–60,000 ms
up to the remaining wall-clock budget of the whole worker invocation. The
supervisor terminates a timed-out provider process group and abandons the
worker. Limits reset on the next invocation. A service needing persistent
quotas or idempotency must enforce them at the provider.

| Diagnostic | Cause |
| --- | --- |
| `grant` | Invalid grant document |
| `capability` | Invalid declaration, missing or incompatible caller declaration, or inappropriate execution mode |
| `capability_denied` | No matching authority for live execution, or no mode selected |
| `capability_limit` | Call, request or recording limit exceeded |
| `capability_timeout` | Deadline expired while waiting for a provider |
| `capability_failed` | Missing executable, failed process or transport error |
| `capability_response` | Malformed, oversized or ill-typed reply |
| `replay` | Invalid recording, incompatible interfaces or missing test recording |
| `replay_mismatch` | Missing, unexpected, out-of-order or unused recorded call |

At a call site, diagnostics identify the zero-based case, function UUID,
one-based site and expression path. An unused suffix is reported at batch
completion. The supervisor withholds results, byte output and recordings
until the entire batch succeeds. **External effects may already have taken
place.** GraphC cannot undo writes sent to providers or promise exactly-once
delivery across a timeout, retry or crash. It never automatically retries
a live call.

Trust the launcher, executable, fixed configuration, working directory and
provider implementation. Providers run with the launcher's OS privileges
and are outside the worker filter. Apply host resource and isolation controls
appropriate to each service. Providers must treat every typed argument as
untrusted data, constrain access to the intended resources, and avoid using
input as a shell command, executable or arbitrary path. The
[sample provider](../../examples/sensor_provider.py) reads a single file
chosen by the operator and uses the argument only as a numeric lookup key.

## Recordings and evidence

Successful live execution returns `external` with `format`, `mode`, `calls`
and `digest`. The `replay` field contains the full recording.

```json
{
  "format": "graphc.replay/1",
  "capabilities": {
    "sensors.temperature": {"params": ["u32"], "result": "f64"}
  },
  "calls": [
    {"case": 0, "name": "sensors.temperature", "args": [42], "result": 20.0}
  ]
}
```

`graphc run --record NEW_FILE` reserves a new owner-only file before
execution and writes the recording there on success. Its normal JSON result
contains `recorded: true` and the summary. With `--stdout` only captured
bytes go to stdout. Use `--record` to keep a recording in that mode.
`--replay` accepts either a recording file or a complete JSON run result
containing a recording and matching summary digest.

The digest is `hash("replay", encode(recording))`. It identifies bytes and
conveys no authenticity. A recording may be authored by hand. Bound its
compact JSON to 256 KiB. Require the exact concrete capability map, a
complete array of at most 256 calls in nondecreasing case order, precisely
the fields above and valid types for every argument and result. A lazy
branch may use no calls, in which case the array is empty. At execution,
consume one row per call in order. Compare case, name and canonical typed
argument slots. Return only the recorded result. Reject any unconsumed
suffix at the end of the batch. No mismatch can dispatch live I/O.

The row deliberately omits function UUIDs, expression IDs and sites.
Extracting a helper or changing code that preserves the interaction sequence
can reuse the same recording. Any implementation change still participates
in ordinary test invalidation. An input snapshot and a recording are
independent test inputs. Neither the recording nor its digest certifies that
the provider is correct or still has the same state.

Unit, integration, property and fuzz tests supply `replay` exactly when
their subject has external requirements. Generated cases share one trace.
A mismatch fails the test. The complete recording is part of the test
revision, and evidence includes its digest and call count. Changing a row
invalidates the observation even when the expected result and program stay
identical. The compile query has no test dependency. Direct live results
are never cached. The counters `external_calls` and `external_replayed`
count only work performed in this request. A cached test hit increments
neither counter.

Recordings may contain sensitive inputs and results. Persisting them in
tests exposes those values to readers of the graph, history, snapshots and
associated artifacts. Use synthetic values for distributable tests. Keep
grant files, private records and secrets out of the repository.

No formal model is provided for external calls. A contract on a function
declaring them is `unsupported` and cannot satisfy a proof policy. SMT
export refuses the same obligation. Pure helpers can still be proved
separately. A replay pass provides empirical evidence for that input.

## Execution boundary and transport

During brokered execution all graph code runs in `graph-runner`.
The compiler emits an ordinary
effectful call to the single reserved symbol `graphc_external`. The worker
keeps process symbol lookup disabled. It installs this fixed bridge only
for brokered requests, alongside `graphc_fail`. Capability names never
become linker symbols. A graph may be compiled without grants. Standalone
executable, C header, object-directory and static-library generation refuse
a selected implementation closure containing external requirements. Such
exports report `requires_worker` in place of a C wrapper name.
[RFC 0060](0060-native-package-bindings.md) extends standalone commands
and services with an explicitly linked adapter. The worker and C library
export rules remain unchanged.

The bridge takes five 64-bit words (UUID halves, one-based source site,
input width and output width) and a pointer to a compiler-owned frame of
68 words. The caller evaluates all operands before writing the frame.
The first four words contain the big-endian digest
`hash("capability", encode([name, resolvedInterface]))` and up to 64 words
contain the inputs. The bridge overwrites the first words with the result.
Each invocation reserves its scratch space once, outside loops. Nested
calls finish before outer frame stores. No host address is a graph value.

The worker setup header gains a Boolean `external`, which requires the
framed entry convention. The terminal magic becomes `GCR\x09`. Success and
guard payloads otherwise retain the [byte output protocol](0023-output.md).
The supervisor keeps its write half open for brokered execution. All
multi-byte fields below are big-endian.

| Message | Fields in order |
| --- | --- |
| Worker request | `GCX\x09`, exact worker implementation stamp, case u8, UUID 16 bytes, site u16, capability digest 32 bytes, input width u8, output width u8, input words |
| Supervisor reply | `GCY\x09`, output width u8, output words |

A worker waits for the entire reply before making another request. The
supervisor accepts only one bounded frame at a time. It checks the stamp,
case order and range, linked function membership, source operation, name,
digest, widths and canonical argument slots before provider dispatch.
The supervisor closes the channel and reaps the worker on failure. Only a
validated terminal result can publish captured output and the recording.

The [Linux filter](0020-worker-filter.md) continues to deny reads during
ordinary execution. For brokered execution it additionally permits native
`read` on descriptor 0, the existing supervisor channel. Writes remain
limited to descriptor 1. No operation opens a file, socket or library in
response to graph data in the worker. macOS retains the existing
process-only isolation. The compiler, object cache publishers, worker,
supervisor and operator-selected providers are trusted components.

## Compatibility

This is an additive change to JSON protocol 2. Existing payloads, GCV
encodings, snapshot envelopes and SQLite schema 7 remain valid. Older
implementations cannot check functions containing the new field or
operation. Upgrade the compiler, CLI, MCP server and worker together.
The type, module, MLIR, LLVM IR, object, contract, SMT, worker and test
queries receive updated implementation stamps. The test stamp covers the
recording, broker, transport and JSON codecs. No graph identity depends on
a provider command, grant file path, timeout chosen for a provider or the
live state of a resource.
