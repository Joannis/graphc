# Upgrading a GraphC workspace

GraphC 0.2.0 is a development build. These instructions also apply to
earlier development builds with schema 6. Keep the previous installation
and an untouched backup until you have checked your applications.

## Move a store

1. Close old authoring sessions and stop writers. Create a separate working
   copy with SQLite's backup API. The example below opens the source read-only
   and creates a new file in a private directory. It includes committed WAL data.
2. Open the copy with the new compiler. This upgrades recognized GraphC
   schemas 1 through 6 to schema 7 automatically. A command that only inspects
   the program can still upgrade the database on open. The older compiler
   cannot open the migrated file.
3. Compare the selected branch and snapshot digest with the old program.
   Resolve the same policy with the new compiler. Rebuild, repeat, then
   compare the aggregate object digest with a cache-disabled build.
4. Switch clients to the new store only after your application checks pass.
   To go back, use the original compiler with the original backup. Keep
   changes made after migration separately.

```sh
# Set old to the path of a trusted GraphC store first.
work=$(mktemp -d)
db="$work/copy.sqlite"
python3 - "$old" "$db" <<'PY'
from contextlib import closing
from pathlib import Path
import sqlite3
import sys

source, dest = map(Path, sys.argv[1:])
dest.touch(mode=0o600, exist_ok=False)
with closing(sqlite3.connect(source.resolve().as_uri() + "?mode=ro", uri=True)) as src:
    with closing(sqlite3.connect(dest)) as dst:
        src.backup(dst)
PY
cli=build/release/graphc
"$cli" version
"$cli" call "$db" graph.history --args '{}'
# The example assumes a program that satisfies the release policy.
"$cli" build "$db" --policy release
"$cli" build "$db" --policy release
"$cli" build "$db" --policy release --no-cache
```

A [portable snapshot](rfcs/0011-portable-snapshot.md) remains an alternative
for moving a single committed program. It contains neither full branch history
nor the local query cache. Use an independently trusted archive digest and
recheck your chosen policy at import. Treat stores, including caches, as
trusted local data. Graph histories and test fixtures can contain sensitive
information.

Schema 6 adds merge parents. It keeps existing revisions, original
first-parent history and metadata intact. Old functions get deterministic
expression IDs on first read. Branches that diverged before this upgrade
can lack a shared assignment, so a merge may need manual review. See
[RFC 0042](rfcs/0042-expression-identities.md) for the matching rules.
The new compiler reads GCS1 and GCS2 snapshots. Archives with explicit
expression IDs use GCS2 and need a compatible reader.

Schema 7 permits [GCV2 numeric values](rfcs/0043-dynamic-values.md) in
existing columns. The schema 6 upgrade changes the version marker without
rewriting any programs. Snapshots can now contain frames with either GCV
version. An older reader cannot import a GCV2 frame. Clients must preserve
the full unsigned 64-bit range and the distinction between `1` and `1.0`.
For input previously sent with paired UTF-16 escapes, check the stored
text against your source. The earlier decoder could map characters from
even supplementary planes onto the preceding plane. The new decoder
preserves the intended scalar. Existing stored text stays unchanged.

[External calls](rfcs/0044-external-calls.md) add optional function and
export declarations and a test recording. Older payloads require no edits.
Older compilers cannot check programs using these features. Upgrade the
worker together with the compiler and regenerate native objects and test
evidence. The new implementation never loads provider grants from a store,
snapshot or signed cache. Enable live I/O explicitly at launch.

[Owned collections](rfcs/0047-owned-collections.md) extend the type
grammar without a store migration. Existing bounded vectors and strings
keep their capacities. Declare `memory` when adopting the new types.
Set `--memory-bytes` on the launcher to reproduce a particular budget.
Regenerate native packages. A format 2 manifest names the additional C11
memory runtime to compile alongside the guard implementation.

[Nested ownership and streams](rfcs/0048-nested-storage.md) require rebuilding
all workers and native clients. Generated layout masks and stream framing
are part of the private ABI. Flat graph signatures retain their meaning.

[Versioned packages](rfcs/0049-versioned-packages.md) use an environment
binding in schema 7. A full snapshot includes the installed graph, lock
and receipts. Keep a portable copy of the lock with `graphc package lock DB
--out graphc.lock`. To resolve or change dependencies, configure the launcher
with `--packages FILE` containing independently reviewed source index pins.
Running an installed graph works offline. An artifact must match the new
compiler's semantics version. Repack from verified sources on a semantics
change and review the new digests.

## Install matched tools together

Run `graphc version` to see the build's compatibility settings.

| Field | 0.2.0 value | Meaning |
| --- | --- | --- |
| `llvm`, `mlir` | 22.1.8 | Exact upstream toolchain |
| `store_schema` | 7 | SQLite schema after migration |
| `semantics` | 14 | Typed operation and effect semantics |
| `object_abi` | 9 | Generated code calling conventions |
| `worker_protocol` | 11 | Compiler to execution worker messages |
| `capability_format` | `graphc.capabilities/1` | Trusted provider configuration |
| `replay_format` | `graphc.replay/1` | Typed external call recording |
| `protocol` | 2 | GraphC JSON protocol |

The output also lists the runtime SQLite, libsodium and Z3 versions, native
and supported targets, and configured worker isolation. These numbers alone
do not establish query compatibility. The [query engine](rfcs/0003-query-engine.md)
checks query implementation stamps, observed dependencies and environments.
Expect new queries for changed compiler or verifier stages, even if a snapshot
digest is unchanged. The cache keeps old records for their original identities.

Install the CLI, MCP server, worker and libraries from the same build.
Rebuild native clients against `find_package(GraphC 0.2 CONFIG REQUIRED)`
and the matching headers. The C++ ABI is provisional. Regenerate C headers,
guard implementations, objects and executables together. Do not mix
different worker protocols or object ABIs.
Custom failure handlers must understand `capacity`, `unicode`, `numeric`,
`allocation`, `invalid_owner` and `missing_key`. Native callers must use the default IEEE floating-point
environment, including gradual underflow and round-to-nearest ties-to-even.

## Compatibility checks

On macOS ARM64 we migrated copies of schema 6 stores with 2 and 1,026
nodes, each containing two branches, five snapshots and one merge parent.
Both retained identical root, snapshot, revision, binding, page, origin
and merge records. GCS2 exports reproduced byte for byte. The previous
compiler rejected the upgraded files. The new compiler preserved the
expression IDs and returned `42` from the merged function, then ran the
[temperature example](../examples/temperatures.json) in each migrated store
with the cache disabled.

On macOS ARM64, commit `1196317` produced schema 5 stores with 2 and
1,026 nodes, exercising dense and paged snapshots. Upgrading copies to
schema 6 preserved the branch heads, snapshots, bindings, page rows,
revisions, edges and origins. Both original GCS1 exports reproduced byte
for byte. Two branches created by the old compiler shared an unchanged
function revision. After migration, independent edits to that function
merged and passed verification. Exporting and importing the result as
GCS2 preserved the expression IDs. The worker returned `42` in both the
original merged store and a fresh, cache-disabled import.

On macOS ARM64 we migrated copies of the release and capacity stores produced
by commit `2e20268` with schema 3. Both kept every stored branch head,
snapshot, dense binding, revision and edge. The first release build performed
two object compilations and two independent reproductions per store. The
next process issued zero query executions, and the cache-disabled build
produced the same object-set digest. The worker returned `42` for `twice(40)`
and `2251799813685248` for a page count of `9223372036854771713` bytes.
The six-node archive imported with its old digest and exported to identical
bytes. These examples cover the scalar graphs tested. Additional node
formats and application policies require their own checks.
