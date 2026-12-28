# RFC 0060 — Native bindings for versioned graph packages

## Decision

A package author declares an ABI and its assumptions. An operator chooses
the adapter bytes and system dependencies at link time. A launcher grants
operations each time it starts the resulting executable. The graph uses
the existing [typed external expression](0044-external-calls.md). Neither
installing a package nor passing verification authorizes execution.

This extends the standalone restrictions in RFCs [0044](0044-external-calls.md)
and [0057](0057-tcp-services.md). It works for a single command and for each
isolated step of a [concurrent service](0059-service-scheduling.md). A library
such as [SQLite](../../examples/native_sqlite/package.json) lives in its own
package. The compiler has no SQLite operations or package-specific lowering.

## Package and semantic identity

Use the [versioned package](0049-versioned-packages.md) fields with
`"format":"graphc.package/2"`, a required `module` and one `native` object.
For example, the following contract imports a value operation.

```json
{
  "abi": "graphc.native/1",
  "library": "probe",
  "version": "1",
  "targets": ["aarch64-unknown-linux-gnu", "arm64-apple-macosx14.0.0", "x86_64-pc-linux-gnu"],
  "assumptions": ["Trust the adapter to read only the given sensor and return Celsius."],
  "operations": {
    "sensors.temperature": {
      "interface": {"params": ["u32"], "result": "f64"},
      "effects": ["device.read"],
      "ownership": "value"
    }
  }
}
```

* Use an identifier for the library and a 1–63 byte ASCII version using
  letters, digits, dot, underscore, plus or hyphen. The version denotes
  the ABI accepted by the adapter. Record assumptions about the actual
  runtime, including any permitted version range.
* Declare at least one supported target triple and one nonempty assumption
  of up to 256 bytes. Lists have at most 32 distinct entries. Each of the
  1–32 operations has a dot-separated capability name, a canonical
  concrete interface, an explicit list of permitted effects and an
  ownership mode. The normal inline value limits apply. No owner, view,
  address or C layout crosses this boundary. Targets can name any platform
  with a GraphC host, which excludes [the iOS triples](0028-cross-targets.md).
* The package must contain a direct call site for each operation and cover
  all its own direct sites, with the same resolved signatures. Recheck
  this while deriving the package artifact and validating installation.
  A semantic implementation uses the same contract verbatim as the
  `external` field of `graphc.applicability/1` with matching targets.
  Native members use `graphc.bundle/4`. The pinned release digest covers
  the contract, graph, tests and semantic records. Ordinary /1 manifests
  and bundle formats /1 through /3 retain their exact encoding.
* An in-place dependency update rejects any change to the native contract,
  even with identical export types. Review a new boundary separately.
  An updated release with the same contract still needs a new package pin.
  No adapter, directory, dynamic lookup, command or linker option comes
  from the graph or package metadata.

## Discovery and composition

Use `graph.describe` with topic `native`, `graph.packages` with `verbose:true`
and the existing `stdlib` methods. A request using `external:"native"` and
`trust_external:true` can select a linked implementation. The candidate
reports its ABI, ownership, assumptions and pending link requirement.
Effect matching includes each external operation and declared effects.
A linked call does not imply the subprocess provider's `process.spawn`.
Creation includes `random.read` for the nonce and the effects of any
declared release for that kind, even when cleanup occurs automatically.
Authorizing creation also authorizes the registered destructor. Include
its effects on the creator if there is no separate release operation.
The adapter must also account for effects on error paths.
Declared permissions do not prove that a particular effect occurred.

The composition planner and resolution checker both track direct resource
wrappers in schedule order. A borrow or release must use a token
from an earlier unconditional creator for the same native contract
and resource kind. The two operations can have different applicability
records. A borrow preserves liveness. A possible release
ends known liveness. A token returned by the final creator would expire at
return. When provenance, lifetime or a more complex wrapper protocol cannot
be established, return a `native_ownership` obligation without proposing
a transaction. Manually authored graphs are subject to runtime checks.
One adapter must serve a given resource kind in a package contract.

A selection can pin replay evidence for each call and still have
`native_assumptions`, `operator_link_required` and
`end_to_end_behavior_unproved` obligations. A native selection cannot
authorize a live subprocess provider. A live or replay-only selection
cannot be substituted at native link time. A typed recording remains
usable with either kind of implementation for offline verification.

## Operator inputs and reproducibility

`graphc build [DB] [--service] --native FILE --exe NEW_FILE` reads a
separate `graphc.native-links/1` document. Omitting `DB` selects the
current project. The [example](../../examples/native_sqlite/build.py)
writes a complete file with computed pins. Its shape is shown here with
placeholders for the two 64-digit lowercase hexadecimal values.

```json
{
  "format": "graphc.native-links/1",
  "target": "aarch64-unknown-linux-gnu",
  "max_resources": 1,
  "bindings": {
    "kv": {
      "package": "example.sqlite",
      "digest": "<installed release digest>",
      "object": "/absolute/path/adapter.o",
      "sha256": "<SHA-256 of adapter.o>",
      "libraries": ["sqlite3"],
      "grants": {"sqlite.open": 1, "sqlite.put": 1, "sqlite.get": 1, "sqlite.close": 1}
    }
  }
}
```

Require the exact host triple, 0–64 live resources and 1–32 bindings with
identifier keys. Each grant limits one operation to 1–256 invocations.
Grant every entry requirement exactly once, including requirements on
untaken paths. Check every direct site against its owning package in the
original snapshot, including when building a module projection. A local
unpackaged external site may use a complete `contract` in place of
`package` and `digest`. A local site cannot use a package grant or vice
versa. Semantic assumptions on reachable implementations must agree
with the selected contract.

Read each regular object once, check its SHA-256 and native relocatable
header, then stage those exact bytes under a private generated name. Limit
each object to 16 MiB and their sum to 64 MiB. The fixed host compiler
receives at most 16 system libraries per binding as `-l` arguments with
identifier names or `c++` or `stdc++`. There is no shell or search path
from a package. A link error leaves the destination uncreated.

The response separates the GraphC artifact, linked executable and
`native` receipt. The `graphc.native-resolution/1` digest uses
`hash("native-resolution/1", encode(receipt))` before adding `digest`.
It covers target identity, entry, service mode, limits and bindings with
contracts, release pins, adapter hashes, grants and library names. The
absolute adapter path is omitted. Keep the receipt with the graph artifact
and executable digests. Relocation of identical bytes preserves the
receipt. A system library name does not pin the dynamic loader or the
installed library bytes. Pin the deployment environment separately.

## Invocation and ownership

Implement the [C ABI](../../include/graphc/Runtime/NativeBinding.h) as a
`const GCNativeProvider graphc_native_ID` using the binding key as `ID`.
For C++ adapters, define the provider with `extern "C"` linkage and catch
exceptions inside each callback. Include `c++` or `stdc++` in the operator's
`libraries` if the object needs the corresponding C++ runtime.

At startup pass one `--grant NAME` per operation. Check the exact set,
the provider's ABI number, library, version and callback before dispatch.
Services also require an explicit `--listen` grant. The
[bridge](../../lib/Runtime/Native.c) checks the compiled origin UUID,
preorder site, capability digest, widths and canonical argument and
result values. There are at most 65,536 dispatch sites and 256 total
calls per command or service step. Counts reset for each step.

`invoke` receives canonical 64-bit frame words in parameter order and
zeroed result storage. Use the same scalar, tag and inactive padding
rules as the [frame ABI](0016-structural-values.md). Return zero on
success. Express expected domain errors as typed results. A nonzero
callback status, malformed result, incorrect token or budget failure
aborts the invocation and discards staged graph output.

| Ownership | Required interface and behavior |
| --- | --- |
| `"value"` | Inline parameters and result, no resource transfer |
| `{"mode":"create","resource":"database"}` | Return a handle. The adapter supplies a non-null owned object and destructor in `created`. The bridge issues the token. |
| `{"mode":"borrow","resource":"database"}` | The first parameter is a live handle. The bridge supplies the pointer in `resource` for the duration of this call. |
| `{"mode":"release","resource":"database"}` | Exactly one handle argument and Boolean result. The bridge retires the token, calls the registered destructor and returns true without invoking the adapter again. |

Each resource kind needs a creator. A handle is a GraphC record with
`generation:u64` and `nonce:u64`. Generation never repeats in one
invocation. Validate both words, liveness, provider identity and kind.
A fresh random nonce distinguishes tokens across steps. A copied token
confers the same access until release. A saved record carries no durable
authority. No native pointer leaves the bridge.

Release outstanding resources in reverse creation order on normal return
and ordinary guard or bridge errors. Forced termination can skip callbacks.
Adapters must tolerate process death. The supervisor never retries an
external call. A rollback of graph state cannot undo native side effects.

## Trust and verification

Treat the adapter, its dependencies, the host compiler and the deployment
environment as trusted. Linked native code runs with the executable's OS
permissions. Constructors can run before the grant check. Grants mediate
graph calls and cannot constrain malicious native code. In services the
callback runs in the isolated step process. Use fork-safe libraries and
account separately for native memory, execution time and external effects.
The graph arena and retained peer buffers do not bound native allocations.

The CLI, MCP server and verification workers never load an adapter.
Use the existing `graphc.replay/1` tests and evidence keys. They establish
behavior on those recordings only. A fresh standalone link always checks
the operator inputs, including on an object or evidence cache hit. Live
results do not enter the query cache. The existing external instruction,
object ABI, worker protocol and storage schema retain their meanings.
Runtime grants, package authority and selection validation are checked
outside cached queries.

`library_profile` revision 3 takes an optional native applicability UUID.
It reads that record through the query context and distinguishes adapter
permissions from sites in the typed closure. `library_binding` revision 2
selects the same profile when computing a native implementation fingerprint.
The existing null-parameter worker and pure profiles retain their previous
output bytes. A native effects edit can change the profile and invalidate
dependent selections while leaving the ordinary graph object and recorded
test reusable. See the [invalidation test](../../tests/Invalidation/SemanticLibrary.cpp).

[Integration tests](../../tests/Integration/native_bindings.py) compare
warm and fresh builds, exercise real SQLite calls in separate processes,
compose by types, replay pinned evidence, reject incompatible grants and
test stale handles and concurrent service steps.
