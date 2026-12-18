# RFC 0049 — Versioned graph packages

A package distributes the semantic bindings of a verified export module.
A dependency graph selects one release per name. Call sites still identify
functions by UUID, so compiling, verifying and executing an installed graph
requires no registry, filesystem lookup or package-specific call operation.
[RFC 0060](0060-native-package-bindings.md) adds an optional native ABI
declaration and a separate operator-controlled link step for those packages.

## Manifest and selection

The public form is a JSON object, decoded with the ordinary GraphC codec.
Application roots can omit `module`. A distributable library needs the UUID
of one [export module](0025-components.md) in the source snapshot.

```json
{
  "format": "graphc.package/1",
  "name": "demo.report",
  "version": "2.0.0",
  "dependencies": {"demo.math": "^1.0.0", "codec": ">=1.2.3 <2.0.0"}
}
```

Names contain 1..96 ASCII bytes. Each dot-separated component starts
with a lowercase letter, followed by lowercase letters, digits or hyphens.
Use full semantic versions of at most 128 bytes with unsigned 32-bit
major, minor and patch components. Numeric components and numeric
prerelease identifiers have no leading zeroes. A release sorts above
prereleases at the same core version. Compare prerelease identifiers as
numbers or ASCII strings, numeric before nonnumeric, shorter equal
prefix first. Build metadata affects identity but has no precedence.
Two distinct artifacts at the same name and precedence make the catalog
ambiguous. There is no implicit preference for a source or a build tag.

A range has at most 256 bytes. Join comparators by one ASCII space and
alternatives by ` || `. Use `*`, a full version with optional `=`,
`<`, `<=`, `>`, `>=`, `~` for a lower bound within the minor line, or
`^` to preserve the first nonzero component and all components to its
left. For example, `^0.2.3` permits `0.2.4` and excludes `0.3.0`.
An exact comparator with a build tag requires the same build. A
prerelease must satisfy a clause containing a comparator that names a
prerelease at that same core version. Unknown fields, self-dependencies
and more than 64 direct dependencies fail during parsing.

Resolve direct requirements first, then remaining names, in lexical order
at each step. Try highest precedence first. Accumulate constraints from
each selected release, check earlier choices again, and backtrack when
they conflict or form a cycle. Distinct packages must have distinct module
UUIDs. Fail closed above 256 selected packages, 4,096 catalog entries or
one million search steps. A search limit is a diagnostic, never evidence
that no solution exists. Selection uses manifests. An incompatible ABI,
a changed guarantee or a failed proof during linking rejects the plan.
Pin a different acceptable version explicitly to try another solution.

`graphc.lock/1` contains `format`, `root` (the entire manifest), and
`packages` mapping each reachable dependency name to a release. Each
release consists of its complete `manifest` and lowercase artifact
`digest`. There are no implicit dependencies. Reject missing, extra,
cyclic, renamed or out-of-range entries. Locked resolution requires the
exact manifest and all selected releases to be present in the launcher's
trusted catalog. Lock identity uses `hash("package-lock/1", encode(lock))`.
Portable lockfiles use the 1 MiB JSON codec. Keep them under source
control. Paths, credentials, timestamps and trust grants never enter a lock.

## Immutable storage and source trust

A `.gcp` artifact is a canonical GraphC value (`GCV`) with five fields.

| Field | Meaning |
| --- | --- |
| `format` | `graphc.bundle/1`, [`/2` for semantic records](0051-semantic-library.md) or [`/3` for generic declarations](0053-semantic-generics.md) |
| `semantics` | [Minimum required semantics](0056-static-text.md#versions-and-validation) derived from member bodies |
| `manifest` | Library manifest including its module UUID |
| `header` | `module` export payload, module `metadata` and `imports` |
| `members` | UUID to `[semanticRecord, bindingData]` for every owned binding |

The semantic record and binding data use the same structure as graph
archives, including nonsemantic expression UUIDs. The artifact digest
covers **all** bytes via `hash("package-artifact/1", bytes)`. The filename
is `<digest>.gcp`. The content limit is 16 MiB per artifact, with the
ordinary GCV depth and element limits. A change to metadata can change
artifact identity while leaving a compiled function reusable.

`graphc package pack` validates the module, computes the owned closure
and verifies the source graph under the selected policy. The closure
includes reachable functions, shared types, constants, attached tests,
fixtures, contracts and proof requests. It stops at imported calls.
A library may call a declared direct dependency's exported functions.
Its header maps each imported UUID to the dependency `package`, selected
`export` label and `interface` digest. This last pin uses the
`package-export/1` domain over the canonical encoding of the full export
descriptor, including the target, expanded signature, effects,
capabilities and guarantee revisions. Unrelated bindings, private or
undeclared imports, and missing members cannot be supplied by an
application. Libraries own their public targets and pinned guarantees.

`graphc package index DIR` inspects local artifacts and creates an immutable
`<digest>.index.json`. The canonical compact JSON object has
`format: "graphc.index/1"` and a `packages` array of releases sorted by
name ascending and version descending, with one trailing LF. Use
`hash("package-index/1", bytes)` over this exact file. The index is
limited to 1 MiB and 1,024 releases. Directory indexing and fetching
accept at most 256 MiB of artifact data per index. New objects are
written privately and linked into place only after flushing. Existing
objects must have identical bytes. An interrupted fetch can leave
verified objects. It installs the index only after checking every release.

Trust is explicit. Obtain the expected index digest independently from
a trusted operator. A digest identifies content and does not authenticate
an author. A local configuration has the following shape, with actual
64-digit lowercase hex values replacing the placeholder.

```json
{
  "format": "graphc.sources/1",
  "sources": [{"directory": "cache", "index": "<reviewed index digest>"}]
}
```

Each of 1..16 entries points to a local directory, absolute or relative
to the configuration file. Do not configure duplicate artifacts.
`--packages FILE` is a launch option. A session pins the reviewed
indexes at launch and checks each selected artifact again at read time.
No graph, MCP tool argument or package can change those paths, choose a
remote source or grant capabilities. A lock is independent of trust.
The indexed contents may be mirrored without changing lock identity.

Only `graphc package fetch BASE --index DIGEST --store DIR` performs
a remote transfer. It also accepts a local source directory. HTTPS uses
the system `/usr/bin/curl` with a fixed argument list, an empty environment,
configuration loading and proxy use disabled, normal certificate checks,
no redirects and bounded time and response size. Only a fixed base and
digest-derived filenames are used. A test-only `--allow-loopback` flag
also accepts `http://127.0.0.1:PORT`. Host credentials, queries and URL
templates are rejected. There are no registry writes or installation
scripts.

## Transaction and compatibility

The portable lock and installation receipts live in one environment
binding at `NodeID::named("graphc.installation/1")`. Its payload contains
`format`, `semantics`, `lock` and `libraries`. Each library name maps to
its header and ordered member UUIDs. Environment edges cover every
member exactly once. The limit is 65,536 owned bindings and 64 MiB total
artifact bytes. The node also has the ordinary GCV limits. Library module
descriptors remain in this binding so libraries can use the same export
names and default entries without changing the application's namespace.
An application can refer only to direct dependencies' public functions.
It can give its own callers public names.

Reconstruct each artifact from the actual immutable graph bindings.
Check its digest, validate module descriptors and imports, and compare
the ownership set with the reachable closure. Do this before verification
and module projection. The CLI and session also perform these checks
before compilation, execution, equivalence comparisons and SMT export.
Run this check even for cached objects. Metadata edits can invalidate an
artifact while leaving its code and semantic snapshot digest unchanged.
Installed members cannot be edited or replaced through the ordinary
editing tools. The receipt is reserved. A graph merge cannot independently
change the lock. A full snapshot archive carries the checked installation.
Importing it requires specification access. A component projection still
denotes its closed graph of functions and obligations as in RFC 0025.

`install` preserves existing pins. Use `update` to solve again or apply a
different reviewed lock. Keep the root name and module stable across
upgrades. A removed dependency must have no remaining consumers.
A retained library may add exports. It must preserve module identity,
existing default entry, all prior public names, function UUIDs, expanded
signatures and pinned guarantees. Reject downgrades and substitution
at the same version. Never overwrite application bindings or transfer a
UUID to a different owner. Each draft can stage one dependency transition.

After linking on a fork, check the full launch policy. Starting at changed
or removed semantic bindings, traverse reverse edges through the old
installation, including unchanged callers in other libraries. Compare
each affected existing export once with [RFC 0046](0046-equivalence.md)
over its full input domain. Unchanged closures need no solver work.
Require a proven result for every comparison, up to 256 distinct targets.
A counterexample, unsupported operation, timeout or unknown result blocks
the upgrade. No live host services run during verification. The checker
reuses existing versioned queries on their exact typed inputs and reports
their actual statistics. Package resolution, integrity checks and review
are recomputed outside the query cache.

A plan review hashes the branch, base commit, input and candidate snapshot
digests, selected lock digest and publication policy in the
`package-review/1` domain. It grants no permissions. The CLI and MCP require
specification access. A stale review, failed check or failed commit cannot
advance the branch. Normal commit checks the policy again and publishes
the graph and receipt under the same branch compare-and-swap. Previous
commits can be inspected and executed offline. The portable lockfile on
disk is an explicit export of this state. No filesystem write is part
of the graph transaction.

## Interfaces

- `GraphC::Verification` provides [version and resolution types](../../include/graphc/Packages/Manifest.h)
  and [packing, installed state and checked planning](../../include/graphc/Packages/Package.h).
  A caller of `plan` provides its own trusted release selection and loader.
  Only a successful plan contains a transaction.
- `GraphC::API` provides [source and store operations](../../include/graphc/Packages/Sources.h).
  A `SessionOptions::sources` object is immutable for the life of a session.
- `graph.package_catalog` and `graph.package_resolve` inspect the launcher's
  releases. `graph.packages` pages the selected snapshot's installed bindings.
  Request `verbose` to inspect interfaces or `include_lock` for the lock.
- `graph.package_install` and `graph.package_update` preview by default.
  Supply `tx`, `preview: false` and optionally `if_base` and `if_review`
  to stage. The latest successful preview can also be replayed with
  `graph.stage_review` in the same session. Replay loads the pinned
  artifacts again and repeats all gates. Publish with `graph.commit` or
  discard with `graph.abort`.
  The CLI wraps these operations and offers `--preview` and `--if-review`.

These formats are additive. Existing graphs, wire protocol 2, schema 7
and the compiler's semantic node representation remain readable.
[Integration coverage](../../tests/Integration/packages.py) exercises
the CLI, MCP, a temporary registry, cache-disabled replay and full
snapshot restoration.
