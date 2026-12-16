# RFC 0024 — Protected public exports

A function's display name lives in metadata. Changing it leaves the semantic
snapshot digest untouched. A release entry point or a public library name
needs a stronger identity. Put those names in an optional module and
resolve them before selecting objects. This design adds no persistent
schema changes or new machine calling conventions.

## Module format

The `graphc.exports/` prefix of a module's string `format` is reserved.
Reject unknown versions in this namespace. Other modules remain opaque.
[The release example](../../examples/release-api.json) is a complete
declaration, applied after [its functions and contracts](../../examples/release.json).

A payload has exactly two fields, `format` set to `graphc.exports/1` and
`interface`. The interface has an `exports` object and optionally an
`entry` naming one of those exports. Use 1–256 case-sensitive names per
module and up to 65,536 per graph. A name starts with an ASCII letter,
followed by at most 62 ASCII letters, digits or underscores. Reject
consecutive underscores for C++ compatibility. Multiple names may bind to
the same function. Reject duplicate public names and multiple defaults
across modules, even when they refer to the same UUID.

Each descriptor contains all of the following.

- `target` is a canonical function UUID.
- `interface` and `effects` are exactly the function's declared signature
  and capabilities.
- An optional `contracts` object pins 1–64 contract UUIDs to local revision
  digests. Each contract must belong to that function. Omit the field for
  an unpinned declaration. A pin identifies a statement with its explicit
  assumption references. Verification still resolves the assumptions
  against the current snapshot.

Require canonical descriptors and derive the sorted set of ABI edges to
targets and contract edges to pins. This also applies to native and imported
records. A module revision covers the entire interface. The graph-wide
`public_interface` digest uses the GraphC hash domain `public-interface`
and canonical encoding of `[1,[uuid,revision],...]` with the export modules
in increasing UUID order, using canonical UUID and digest strings. Adding
a public name or moving it between modules changes this digest. A function
body edit, private addition or display rename preserves it.

## Authority and verification

Adding, changing or removing an export declaration requires specification
access. Grant it only to a trusted editor or importer. Implementation access
can change metadata. An atomic batch can change a function signature and
its exports together under specification access. A stale ABI, effect or
contract pin rejects the whole batch. Three-way merges pass the same checks.
A diff flags changes to the default and shows up to eight changed public
bindings per module. Use `graph.exports` on both views for the full listing.

The persistent `check_module` query reads the module revision, function
kinds and ABI/effect facets, and pinned contract revisions. The result
is the checked module revision. The global validation pass assembles the
name table and enforces uniqueness even when every individual module
check was reused. No proof follows from an interface check. Full policy
resolution independently requires all tests and proofs, including all
pinned contracts. Scoped function checks do not certify a release.

A cached module check is eligible for signed exchange on the same terms
as other built-in queries. Its implementation version and recorded
dependencies still have to match. The interface digest alone establishes
neither executable identity nor verification status. Select a reviewed
snapshot and require a verification policy for deployment. Use a GraphC
version implementing this RFC at every authoring and release boundary.
Older binaries treat these declarations as opaque data.

## Selection and embedding

- `graph.exports` returns the selection mode and, for protected graphs,
  the digest. Choose `entry` by exact public name for `graph.compile` or
  `graph.execute` and optionally require `expect_interface`. These new API
  selectors never use metadata. Direct UUID operations still work for
  internal code. They do not enforce a visibility boundary.
- With public exports, CLI `--entry` accepts only public names. Implicit
  selection for `run` and `build --exe` requires a declared default.
  `--root UUID` selects a function directly. Use `--expect-interface DIGEST`
  to reject a missing or changed public interface before execution or
  output. Without exports and without a pin, the CLI preserves the
  [legacy selection rules](0014-native-applications.md).
- Each emitted unit retains its UUID symbol. The generated header provides
  a `graphc_export_NAME` macro for each public name whose implementation is
  included. The object manifest lists these aliases and module UUIDs.
  A filtered build reports the whole graph's interface digest even if only
  a subset of its names is available. The object-set digest covers only
  the target and object identities. Changing the default can change which
  executable is linked while all object queries remain green.

See [the native builders and lookup API](../../include/graphc/Semantics/Module.h).
The low-level database and C++ calls are trusted operator interfaces. Use
`Session` at an agent boundary.
