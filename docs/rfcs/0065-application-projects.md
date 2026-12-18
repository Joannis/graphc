# RFC 0065 — Source applications

## Decision

An application owns a package root and one local entry. In a trusted
project, `graphc.app.json` is a discovery marker alongside the existing
[project](0054-project-discovery.md) and [workspace](0064-package-workspaces.md)
markers. Keep the graph, compiler and execution boundaries. Elaborate
sources in a detached graph, verify it, then use the existing program,
service and native linkers. Use the existing package solver, lock, object
and query formats. There is no global application cache key.

## Inputs

`graphc init --template command` creates an example returning 42.
`graphc init --template service` creates an HTTP handler and four
fixtures covering startup, an incomplete request, GET and HEAD. It uses
the bundled `std.net`, `std.http` and [`std.resource`](0071-service-action-lifetimes.md) releases. Plain `graphc init`
retains its bundled-library bootstrap behavior. Scaffolding refuses
collisions with source files, a managed application or a populated store.
Use [`--checked`](0073-checked-projects-and-results.md) to start with a
`graphc.app/2` descriptor. The following example shows the original
descriptor accepted by either template without the flag.

```json
{
  "format": "graphc.app/1",
  "kind": "service",
  "entry": "$main",
  "imports": {"send": ["std.net", "send"]}
}
```

* Require a `graphc.package/1` root in `package.json` with a stable
  module UUID and direct dependencies. Resolve the optional `imports`
  map against public exports of direct dependencies. No implicit
  transitive imports. Pinned public UUIDs remain usable.
* Load `graph.json`, optional `contracts.json` and `tests.json` as the
  same create-only batches as a workspace member. Keep exact fixture
  and declaration identities across builds. The entry must resolve to
  a local function by UUID or alias. A service must have the service
  signature. Only services may name an optional `transport`, which must
  be a direct dependency with a transport contract. Enforce that package
  when linking.
* Commit `graphc.lock` alongside the above inputs. It is the ordinary
  portable exact solution. `--locked` requires it. All modes preserve
  existing pins. `add` accepts new direct ranges and may extend the
  solution only if every existing digest survives. Refuse out-of-band
  manifest or lock edits that disagree with the installed root.
* Use the launcher's `--packages FILE`, inferred project sources or
  `GRAPHC_PACKAGES` for additional local releases. An explicit selection
  takes precedence. Supplement missing standard dependencies from the
  shipped recipes. Store verified selected artifacts and a relative
  sources index in `.graphc/app`. These bytes allow subsequent offline
  builds of the locked solution. Check their digests even on a warm
  installation. Project files cannot request network fetches.

## Publication and review

Use the default `.graphc/graph.sqlite` and its existing evidence cache.
Hold nonblocking directory locks on the root and generated directory.
Preview, test and worker execution may create local cache files. They
leave the manifest, pins and project head alone. Installation, add and
build check the combined candidate with at least the tested policy,
then also satisfy any additional launcher policy. Reuse the normal
installation checks and graph edit authorization. A detached verification
transaction has no authority to advance a branch.

The `app-review/1` digest covers the source read set and proposed edits,
base commit and graph, proposed snapshot, entry, solution, target,
policy, runner and solver settings. `--if-review` rejects stale work.
The review covers the graph and its dependencies. The operator approves
native inputs independently. Review, catalog and artifact identities are
separate. Statistics aggregate actual bundled, dependency and application
work. A fresh program link may reuse all compiled objects and test evidence.

Protect independent graph edits, including metadata omitted from semantic
hashes. `.graphc/app/state.json` records `graphc.app-state/1`, the snapshot
digest and an ordered digest of exact binding data. Fail on disagreement.
Only replace previously managed local bindings. Check inputs again after
verification and linking. Replace selected files conditionally and commit
the graph last. Restore files on ordinary publication errors. A crash may
leave unselected artifacts or mismatched files. Preserve any manual edits
and restore a consistent source checkout in a fresh directory before
rebuilding. There is no filesystem and SQLite crash-atomic transaction.

## Linking and running

Build a new private `.graphc/app/build-UUID/program`. Return its path,
executable digest, object set identity, actual link count, target and,
where relevant, native receipt and link document. No graph field names
a host file to execute. The operator can supply prebuilt `--native FILE`
links or explicitly authorize local compilation with `--adapters FILE`.
For a checked application that supplements package operation rules, use
[`graphc.adapters/2`](0074-checked-package-links.md) and review the
effective policy in addition to the binding fields shown below.

```json
{
  "format": "graphc.adapters/1",
  "workspace": "../packages",
  "max_resources": 1,
  "bindings": {
    "db.sqlite": {
      "sha256": "<reviewed adapter.c SHA-256>",
      "libraries": ["sqlite3"],
      "grants": {"sqlite.open": 1},
      "use_search_paths": false
    }
  },
  "transport": null
}
```

This example illustrates the fields. Supply the actual operations
reachable from the entry. A binding lists its approved libraries and
per-operation ceilings as an object or a path to a JSON object. The
optional transport object has `package`, `sha256` and `libraries`.
Paths resolve from the selected approval file. An optional
`use_search_paths` controls the operator's `--include` and
`--library-dir` directories for that adapter, defaulting to true.
Compare the workspace lock with each installed release, check the
member manifest and adapter recipe, and verify the source digest before
compiling. Use the fixed compiler driver and validate symbols, target,
operation sites, grants, ABI and object identity during native linking.
Treat all native inputs and library search paths as trusted. A project
cannot activate its own approval file.

`graphc run` executes in the worker, accepting typed JSON arguments,
an optional input snapshot and a replay. With no arguments a service
with i64 state takes the start event and state zero. A returned action is
data. `--standalone`, explicit native linking or a trailing `--listen`
selects a separate linked child. Forward the operator's arguments after
`--` without a shell, preserve standard streams, forward termination and
return the child status. Live calls still require explicit runtime grants.
Native applications are trusted executables outside the worker sandbox.

## Agent interface

The `graph.app_*` methods use one launcher's selected root.
`app_init`, `app_install`, `app_build` and applying `app_add` require
specification access. `app_add` previews by default and applies only
with `if_review` over the same package map. `app_preview`, `app_test`
and `app_run` can check a detached candidate. Use
[`app_obligations`](0072-application-obligations.md) for a draft's
outstanding work and `graph.output` for
further output pages on the same connection. No MCP argument selects a
path, compiles adapter source, grants live calls or opens a listener.
The launcher may supply approved prebuilt objects via `--app-native`.
Explicit database mode has no source-project authority.
