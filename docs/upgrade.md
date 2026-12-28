# Upgrading a GraphC workspace

GraphC 0.2.0 is a development build. These instructions also apply to
earlier development builds with schemas 1 through 7. Keep the previous installation
and an untouched backup until you have checked your applications.

## Move a store

1. Close old authoring sessions and stop writers. Create a separate working
   copy with SQLite's backup API. The example below opens the source read-only
   and creates a new file in a private directory. It includes committed WAL data.
2. Open the copy with the new compiler. This upgrades recognized GraphC
   schemas 1 through 7 to schema 8 automatically. A command that only inspects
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
Running an installed graph works offline. The compiler checks the minimum
semantics required by the actual package members. Existing semantics 14
artifacts keep their original bytes and digests. A package that uses
[static UTF-8 output](rfcs/0056-static-text.md) requires semantics 15.
A [generic declaration](rfcs/0053-semantic-generics.md) requires
`graphc.bundle/3` even if its operations still use semantics 14.
[Native package bindings](rfcs/0060-native-package-bindings.md) use
`graphc.package/2` and `graphc.bundle/4`. Existing releases and lockfiles
remain valid. Review any change in native assumptions as a new trust
decision. An ordinary package update rejects a changed native contract.
To relink a new compatible release, update the operator file's package
digest. It is separate from the graph lock and stays out of snapshots.

[Package transports](rfcs/0061-service-transports.md) use `graphc.package/3`.
Both transports and `graphc.package/2` manifests with named launch options
use `graphc.bundle/5`. Upgrade all readers before installing these releases.
Use `graphc.native-links/2` with `library_dirs` on every binding and either
a pinned `transport` object or `null`. Existing v1 links remain valid for
adapters without options. Relink to enable `--state -` or a transport.
No graph store or worker protocol migration is needed for this extension.

## Add TCP and HTTP to an existing project

`graphc init` preserves an existing eight-package lock, including
on a fresh checkout. For a default `local.app` project, make a
backup and start in a working copy with no other writers. Generate
the new sources and lock in a separate directory and preview the
dependency change against your project's graph.

```sh
next=$(mktemp -d)
graphc init "$next"
new="$next/.graphc"
db=.graphc/graph.sqlite
graphc package update "$db" --packages "$new/sources.json" --locked "$new/graphc.lock" \
  --allow-spec-changes --policy tested --preview > "$next/preview.json"
jq '{ok,changes,compatibility,review}' "$next/preview.json"
```

Review the changes before continuing. Expect only `std.net` and
`std.http` additions, successful verification and no affected
consumers. Custom manifests need a separately resolved lock including
their own dependencies. Apply the reviewed plan, confirm that the
result matches the proposed lock and copy the matching local catalog.

```sh
review=$(jq -er 'select(.ok) | .review' "$next/preview.json")
graphc package update "$db" --packages "$new/sources.json" --locked "$new/graphc.lock" \
  --allow-spec-changes --policy tested --if-review "$review" &&
  graphc package lock "$db" --out "$next/installed.lock" &&
  cmp "$next/installed.lock" "$new/graphc.lock" &&
  cp "$new/catalog/"* .graphc/catalog/ &&
  cp "$new/sources.json" "$new/graphc.lock" .graphc/ &&
  graphc init
```

The final initialization should report `unchanged` and ten installed
packages. Keep the updated portable lock and restart MCP. The service
packages grant no live I/O. See [the launch protocol](rfcs/0057-tcp-services.md).
Relink a service to use [concurrent scheduling](rfcs/0059-service-scheduling.md).
The entry layout and package releases are unchanged. Without new launcher
options the server still accepts one peer at a time.

## Recheck a pinned program

The package lock pins releases. A [resolution](semantic-library.md#specialize-and-pin-a-program)
also pins the selected calls and their evidence. A different verifier,
solver configuration, target or policy can invalidate a resolution even
when the lock and program body are unchanged. `graphc init` leaves pins
alone. Inspect the project's paths with `graph-mcp --show-project` before
opening a working copy.

First try the original launcher settings and `stdlib.specialize` with
`request.resolution` set to the original `id` and `revision`. For an
intentional verifier change, follow this procedure on the copy, with
specification authority. It covers the case where only the evidence
changes.

1. Read the old environment node with `graph.query`. Keep its revision,
   `payload.request` and `payload.entry`. Inspect the selected target,
   policy, assumptions and postcondition.
2. In a disposable draft remove that environment node with `graph.remove`
   and `if_revision`. Call `stdlib.compose` in the same draft with the
   saved request and its original `entry`. Leave the existing body,
   contracts and tests in place. Abort the draft after saving the proposal.
3. Check that the plan is compatible with the intended domain and
   guarantees. Review all obligations. For an evidence-only update, the
   sole proposed change creates a replacement environment binding with
   the same UUID and a new revision. If the body or wiring would change,
   review a new program and its consumers separately.
4. Preview the removal and replacement together in a fresh transaction.
   Apply that batch with `if_review` and commit it under the intended
   policy. Keep both changes in one transaction. Recheck all affected
   resolutions together when several pins need replacement.
5. Replay the new pin. Compare the observed behavior and checked
   selections with a cache-disabled run. Keep the prior snapshot for
   use with the original toolchain.

The [generic interval test](../tests/Integration/semantic_generics.py)
exercises this procedure by changing the solver timeout and checking
that the wrapper body and request keep the same identities.

## Install matched tools together

Run `graphc version` to see the build's compatibility settings.

| Field | 0.2.0 value | Meaning |
| --- | --- | --- |
| `llvm`, `mlir` | 22.1.8 | Exact upstream toolchain |
| `store_schema` | 8 | SQLite schema after migration |
| `semantics` | 15 | Typed operation and effect semantics |
| `object_abi` | 9 | Generated code calling conventions |
| `worker_protocol` | 11 | Compiler to execution worker messages |
| `service_format` | `graphc.service/1` | Native TCP event and action interface |
| `capability_format` | `graphc.capabilities/1` | Trusted provider configuration |
| `replay_format` | `graphc.replay/1` | Typed external call recording |
| `package_format` | `graphc.package/1` | Library or application manifest |
| `native_package_format` | `graphc.package/2` | Library manifest declaring a native contract |
| `native_abi` | `graphc.native/1` | Standalone adapter ABI |
| `native_link_format` | `graphc.native-links/1` | Operator-supplied native links |
| `transport_package_format` | `graphc.package/3` | Library manifest declaring a service transport |
| `transport_abi` | `graphc.transport/1` | Connection-scoped stream adapter |
| `service_link_format` | `graphc.native-links/2` | Native links with transport or launch options |
| `lock_format` | `graphc.lock/1` | Pinned dependency graph |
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
