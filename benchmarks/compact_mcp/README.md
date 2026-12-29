# Compact MCP fixture

This client-side experiment measures how much of an editing conversation
a host can express with a small typed grammar. Both arms use the existing
graph-mcp stdio server, selected tools, structured-only replies and critical
policy. No server API, launch defaults, permissions or storage changes.

## Run from the repository root

Use the dev build with tests enabled. The paired runner and negative checks
need only Python's standard library. Each task uses a temporary SQLite store
and a fresh server per arm. CTest runs both scripts.

```sh
set -e
cmake --preset dev
cmake --build --preset dev
ctest --preset dev -R '^api\.compact_mcp'
d=benchmarks/compact_mcp
out=$(mktemp -d build/compact.XXXXXX)
python3 -B "$d/run.py" --bin build/dev --trace "$out/trace" > "$out/results"
```

Optional token measurement uses Python 3.12, uv and a pinned public tokenizer.
Only the tokenizer file and a wheel are needed. Count locally in the same shell.

```sh
curl -fsSL https://huggingface.co/nvidia/NVIDIA-Nemotron-Labs-Dory2.0-4B-BF16/resolve/d6a003a0790b0bf3b9b03a3b3f9e452b4b50d5be/tokenizer.json -o "$out/tokenizer.json"
uv venv --python 3.12 "$out/env"
p="$out/env/bin/python"
uv pip install --python "$p" --only-binary :all: --no-deps tokenizers==0.22.2
"$p" -B "$d/count.py" "$out/trace" --tokenizer "$out/tokenizer.json" > "$out/tokens"
"$p" -B "$d/report.py" "$out/results" "$out/tokens"
```

## What the host does

[Channel.send](channel.py) accepts a UTF-8 JSON array of 1–8 operations
up to 8,192 bytes. The fixture supports the listed unary i64 functions only.
For example, send `[["q","increment"]]`, then substitute the returned handle
for H in `[["m","H",["add",1,"x"]],["t","H",-8,-7],["v"]]`.
The host supplies the transaction and expands consecutive edits and tests
into a preview and reviewed stage. Staging expires every handle. Reinspect
before another edit. The specialized refactor r requires equivalence.
Use p for an explicit base comparison and e for historical evidence by
session index. Errors stop the batch. Earlier staged groups remain private.
Only the harness commits after verification. Discard a failed session.

Each arm replays the same solution. The baseline records one scripted
action per expanded MCP call, a cold tools/list and full structured results.
The compact arm uses the grammar instead of discovery, batches decisions
and projects results. Both use identical compiler operations. A cached
catalog or parallel baseline would change the comparison.

[The judge](run.py) checks the committed body and exact new test for a
typed edit and reuse of an existing function. For the refactor it checks
uncached equivalence to the seed snapshot. It separately runs uncached
critical verification after a warm recheck. Any mismatch aborts the run.
The [negative suite](test_channel.py) covers malformed requests, stale
handles, an unsupported proof domain, a disproven edit, repair and discard.

Inspection presents the unary argument as `"x"` at any nesting depth, matching
the edit grammar. Raw evidence retains the original GraphC representation.
Call targets in inspected bodies remain UUIDs. Query the corresponding
function to get a current handle before constructing a call.

## Historical scripted run before argument projection

Compiler baseline 85b52d5de4cbd59bb8d1c5017239297374d1ee89 (also recorded
as pin, not inferred from the supplied binary), LLVM/MLIR 22.1.8 dev,
M4 Max. Three related synthetic tasks from examples/release.json, one pass
with alternating arm order. Totals except median times.

| Measure | Selected MCP | Compact MCP |
|---|---:|---:|
| Fresh acceptance | 3/3 | 3/3 |
| Verification failures in positive cases | 0 | 0 |
| Scripted turns | 18 | 7 |
| Setup round trips | 6 | 3 |
| Subsequent compiler calls | 18 | 18 |
| Setup bytes | 48,594 | 2,118 |
| Subsequent wire bytes | 23,346 | 23,346 |
| System and user tokens | 12,041 | 626 |
| Tool tokens | 9,397 | 279 |
| Scripted action tokens | 1,700 | 178 |
| Median launch through draft verification, ms | 380 | 348 |
| Median through independent acceptance, ms | 1,326 | 1,322 |

Wire counts include initialization through draft verification. Total time adds
commit, warm verification, teardown and fresh checks. Seeding is excluded.
The pinned Dory tokenizer counts individual message contents including final
tool replies without chat wrapping. Random identifiers vary. The optional
stateless_prompt field sums preceding content at every action under hypothetical
full replay. No model ran. Actual prompt, generated and cached token usage,
inference speed and autonomous completion remain unknown. The narrow grammar
encodes a specific refactor. These numbers cannot establish general speedup.

## Capability reuse over stdio

`reuse.py` measures scripted selections of text and byte encoders for
standard padded Base64 and of signed minimum. Initialize a separate
project for each revision with its matching release tools. Run the same
script and `tiktoken` version on both arms.

```sh
dir=/path/to/release/build
project=$(mktemp -d)
"$dir/graphc" init "$project" --jobs 3
python3 benchmarks/compact_mcp/reuse.py --bin "$dir" --project "$project" --mode semantic
python3 benchmarks/compact_mcp/reuse.py --bin "$dir" --project "$project" --mode compact
python3 benchmarks/compact_mcp/reuse.py --bin "$dir" --project "$project" --mode selection
```

Choose `semantic` for the nested request available before RFC 0173.
The `compact` arm measures RFC 0173 and the `selection` arm opts into
[RFC 0178](../../docs/rfcs/0178-compact-selection-replies.md).
The same fixtures and isolated execution workers check all three forms.
The script saves each call's exact stdio request and response, the selected
function pin and evidence scope, and elapsed time. It counts argument JSON,
the advertised workflow schema, structured content and the full call envelope
separately. A follow-up creates and executes a typed function calling the
selected function in the pinned view, then discards the draft. Each round
trip is included in the task total. Setup contains initialization and
tools/list once per client and a separate initial snapshot lookup.
The session totals count setup once for all cases. Retries count additional
scripted calls after a failed attempt. All fixtures must succeed on their
first attempt. Token counts are scripted `o200k_base` stdio counts.
