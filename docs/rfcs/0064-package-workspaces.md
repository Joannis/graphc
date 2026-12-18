# RFC 0064 — Local package workspaces

## Decision

Use one source builder for `graphc package` and the seven
`graph.package_*` workspace methods. A workspace is a set of local graph
sources that can be resolved, verified and packed together. An installed
project is a separate consumer. A successful workspace build selects a
local catalog. It never advances an application branch or a registry.

Use the existing manifest, resolver, artifact, receipt, query cache,
obligation, verification and evidence implementations. No new store
schema or global library version is needed. The input and review formats
below are new. Generated modules and semantic records retain their
existing graph formats and validation rules.

## Source layout

`graphc.workspace.json` marks the project root. Member names are ordinary
package names, each naming one immediate child directory. Use at most 64
members and direct external dependencies combined. A member may use a
sibling only by declaring it in its own manifest. Reject duplicate
members, self-dependencies, cycle and version conflicts, duplicate module
IDs and ambiguous releases. When `standard` is true, reserve `std.*`
for the standard packages shipped with the compiler.

```json
{
  "format":"graphc.workspace/1",
  "name":"local.packages",
  "version":"1.0.0",
  "members":["demo.base","demo.web"],
  "standard":true,
  "dependencies":{"std.http":"^2.0.0"}
}
```

The root depends directly on the exact member versions in addition to
`dependencies`. A root dependency grants no implicit import to a member.
Each member has these files.

| File | Meaning |
| --- | --- |
| `package.json` | A canonical GraphC package manifest with module UUID. |
| `graph.json` | A create-only batch of typed declarations and optional `refs`. |
| `contracts.json` | Optional batch of contract or proof declarations. |
| `tests.json` | Batch of tests. Each public function needs an example. |
| `exports.json` | Export map, optional default `entry` and optional identity convention. |
| `adapter.json` | Optional pin for local C source implementing a declared native or transport boundary. |

Append source batches in table order. Limit each document to 1 MiB,
the source read set to 64 MiB and a member to 4,096 changes. Accept
`graph.create` and `graph.add_test`. Resolve forward references using
the normal field-aware batch resolver. Use explicit UUIDs, pinned aliases
or deterministic module-relative `$name` declarations. Derive omitted
test IDs from the module and zero-based fixture position. Assign explicit
test IDs to keep identity when moving fixtures. Expand structured
blocks and infer declarations on the complete private candidate before
deriving export signatures.

An export maps a public label to a local function UUID or alias. It may
also contain `{"target":"$function","semantic":{...}}`. The optional
description uses the standard semantic binding schema. Default to the
package-qualified label, function description, exact numeric semantics
and generic CPU applicability. Generate capability, specification,
implementation, evidence and applicability nodes through the existing
library builder. Pin each public contract's actual graph revision. Use
the first declared contract as the primary specification. Without a
contract, the evidence is empirical and there is no proved postcondition.
Generate native applicability only from the member's matching contract.
All binding identities are checked for collisions.

Existing packages may request `"identity":"segments/1"` in `exports.json`.
This preserves the UUIDs of the original GraphC package workspace. Replace
the second UUID group of the function by `e001` through `e004` for its
implementation, capability, specification and evidence. Use the module
with `e005` or `e006` for shared portable or native applicability.
Unassigned test IDs use the module UUID prefix and a final group of
`1` followed by the eleven-digit decimal index. Prefer ordinary named
identities for new workspaces.

## Selection and evidence

Solve the requested manifest closure with the existing highest-first
bounded solver. Use local manifests as temporary candidates, then replace
them with real checked artifact digests in dependency order. A scoped
test or preview visits only the selected member and its dependency
closure. It returns `scope` and compares just those selected releases
against the workspace lock. Omitting other members does not report
their removal. Use a full preview to pin the build inputs
with `if_review`. Bundled libraries use the same embedded recipes as
`graphc stdlib build`. Additional local catalogs come from the launcher.
No input file can request a download, provider process or build script.

Assemble each package on an empty detached transaction with its exact
imports. Enforce the tested policy, verify the claims and pack the checked
snapshot. Check all selected packages together to catch collisions and
invalid cross-package use. Enforce the launch policy on the combined
graph as well. A failing graph cannot select artifacts. Independent
verification steps share the existing content-addressed query cache in
`.graphc/workspace/verification.sqlite`. No project commit is needed.
The aggregate statistics include work checking dependencies, local
members and the combined graph. An uncached run can execute the same
dependency test in more than one context. A warm hit counts only as
reuse.

Use a normal `graphc.lock/1` as `graphc.workspace.lock`. This file is
portable and consumable by `package install --locked`. Keep it with
sources. Local edits may advance development artifacts. Existing external
pins stay fixed on a normal build. `--locked` requires the complete
verified lock to match. Adding a dependency reviews the new edge and
retains existing external pins. A named upgrade reopens just that
dependency. An unqualified upgrade allows a new complete solution.
These operations change the workspace only. An installed application
still passes the existing package transition checks, including protected
exports, native boundaries and required equivalence proofs.

`preview`, `test` and `audit` change no source, lock or catalog selection.
Audit requires the exact lock, rechecks all selected local artifacts and
reports the declared trust boundaries. It does not assess third-party
library correctness or perform a network advisory lookup. A full
preview returns a `workspace-review/1` digest for `build`. `add` and
`upgrade` preview by default. Repeat the request with `if_review` to
apply. Bind the operation, source read set including prior pins, requested
edit, solution, policy, target, worker and adapter declarations. Recheck
everything on apply. Review never grants write authority.

## Files and trust

The CLI selects a root by project discovery or `--workspace DIR` and
may select a generated directory with `--build-dir DIR`. MCP takes the
discovered or launcher-selected `--project` root. No workspace method
takes filesystem paths. With `--db` alone, the workspace API is disabled.
Source, lock and catalog writes through MCP require specification access.
Use the workspace cache independently from any application database.
At launch, the project’s own source configuration takes precedence over
the generated workspace catalog. Restart MCP to discover a new selection.

Use fixed file names, validated package names, bounded regular files,
private temporary files, cooperating locks on the workspace and build
directories and a final input comparison. Use a dedicated build directory.
Create a wildcard `.gitignore` only in an empty generated directory.
Write the canonical absolute path of the catalog. When reading a
selection, allow different paths to the same directory and open it
through the verified build path. Reject another catalog even if it
currently contains identical bytes.
Store immutable objects first. Replace each mutable file by
rename and switch `sources.json` last. Roll back earlier replacements on
ordinary write errors. A crash can leave unused objects or a mismatch
between source, pins and catalog. Use `audit` and a reviewed rebuild to
recover. This is a local workspace with trusted directory ownership,
without a multi-file crash transaction or isolation from a concurrent
privileged filesystem writer.

## Adapter declarations

```json
{
  "format":"graphc.adapter/1",
  "id":"probe",
  "language":"c11",
  "source":"adapter.c",
  "sha256":"<64 lowercase hex characters>",
  "libraries":["sensor"]
}
```

Only native and transport packages may declare a local adapter. Check
the source pin, closed schema and library labels during planning.
The declaration is a local build input and stays outside the portable
package. The release identifies the abstract ABI, target and trust
boundary. Source identity, compiled object identity and launch authority
are separate. An adapter-only change invalidates a source review. It
does not invalidate tests that replay the same portable graph and never
load an adapter. Keep object export checks out of the worker query inputs.
Changing the recorded calls or their declared interface still invalidates
the corresponding test evidence.

Only the operator's explicit `graphc package adapter NAME --out NEW_FILE`
invokes the fixed host C driver, using a checked source copy and the
matching embedded GraphC headers in a private directory. The operator
can pin the source independently with `--if-source` and provide system
include and library directories. Compile for the current host. Check the
object architecture and exported definition of `graphc_native_ID`,
`graphc_native_2_ID` or `graphc_transport` according to the package ABI.
The transport name is fixed, so its declaration ID is descriptive.
Emit an exclusive object and SHA-256 link fragment. A C compiler processes
trusted native source with the operator's privileges. Review the adapter,
external headers and libraries. Neither the compiler nor the declaration
establishes their correctness. The object still needs a reviewed native
link document, an allowed target and explicit runtime grants. MCP cannot
compile or load a package adapter.

`api.workspace` exercises clean and incremental builds, locked replay,
failed changes, review conflicts, local and indexed dependencies, adapter
compilation, live grants, recorded calls, audit failures and MCP discovery.
