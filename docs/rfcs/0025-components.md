# RFC 0025 — Moving a closed library between graph stores

Use a [public module](0024-public-exports.md) as the root of a reusable
component. A component is an ordinary closed graph snapshot. It needs no
package database, network service or new wire format.

## Membership and identity

1. Start with one module and its exported functions.
2. Follow function calls to a fixed point, visiting each UUID once.
   Include [typed constants](0032-typed-constants.md) and
   [type definitions](0036-shared-layouts.md) read by each selected function.
3. Include all tests and contracts attached to the selected functions.
   Include proof requests for the selected contracts and
   [fixtures](0030-fixtures.md) used by the selected tests.
4. Require the selected UUIDs to resolve every outgoing edge. Reject a
   dangling reference even if the full store contains the missing target.

Aliases, shared helpers and recursive groups each produce one binding per
UUID. Incoming application calls and contracts that merely depend on a
library guarantee are excluded. Other export modules are excluded even
when they export some of the same functions. Component membership follows
the graph's edges. Full policy verification checks that executable and
verification edges match the declarations.

`Snapshot::subset` constructs an immutable view with a local commit number
of zero, its own reverse edges and the ordinary snapshot digest. This view
can outlive the source store. Lazy pages stay alive via shared ownership.
The component digest includes local implementation and obligation
revisions. As with other snapshots, the [archive digest](0011-portable-snapshot.md)
also includes metadata. Editing an unrelated caller leaves both unchanged.

`graph.component` previews membership in a committed view or draft. Its
`snapshot` field identifies the enclosing view and `component` identifies
the projection. The optional kind filter restricts the paged listing.
Counts and component identity always cover the entire selection.

## Verification, compilation and signing

Pass `--module UUID` to `graphc verify`, `build`, `run`, `snapshot export`
or `cache export`. Use `module` with `graph.verify` in a session. The
`snapshot` in a scoped result is the selected component. `source_snapshot`
identifies the enclosing graph. CLI `commit` is the enclosing commit.
The selected policy, entry selection and interface pins apply to the
projection. The release policy cannot count integration tests outside it.
Success on this view never authorizes a full-graph commit.

A projection of a committed snapshot privately retains that commit number
and semantic digest as provenance. Projection does not accept replacement
nodes. Subsets of drafts have no signing provenance, even for an unchanged
preview. [Signed export](0008-cache-exchange.md) must match the source
commit and digest in the producer's store. It validates reads against just
the component and signs the component digest in the ordinary v1 manifest.
No draft record becomes eligible through selection alone. Signing remains
lookup-only on a local-only producer. The operator must independently
establish worker trust before importing a cache.

Preview a component before sharing. Functions, attached tests including
fixtures, metadata and evidence can all contain private data. A scoped
manifest only references selected records. Always use a new transfer
directory when sharing with a different audience. Files left by an earlier
export in a reused directory could contain other programs.

## Additive import

Ordinary import still requires an empty destination. With `--compose`,
the CLI accepts a [GCS1 or GCS2 archive](0011-portable-snapshot.md) containing
exactly one export module and its closure. It uses a single destination
draft. Verify ordering, integrity and the optional archive pin. Rebuild
the file's own binding set and check its semantic digest and closure.

- A new UUID adds the archived revision, metadata and expression IDs.
- A UUID with an equal revision shares the local node. Preserve the local
  display name, metadata and expression IDs. Report the shared count and the number of
  metadata differences.
- A different revision at the same UUID is a conflict. Never replace
  an existing implementation or specification during composition.
- Reject any unresolved reference, unrelated node, public name conflict
  or second default entry. New exports require specification authority.
  A library intended for composition should normally omit its default.

Run the selected policy over the **entire combined snapshot** before
publication. An error, unmet policy or concurrent branch change leaves the
head unchanged. A successful import records a commit, even if all nodes
were shared. Repeating the operation can therefore record the same
semantic digest under a new local number. Validated query results can
outlive a failed draft under the existing cache rules.

The native `readArchive` with `ImportMode::Compose` stages a generic
closed addition. Its `content` view retains any local metadata on shared
nodes. Use [componentRoot](../../include/graphc/Verification/Component.h)
for the single-module restriction, then enforce permissions, verify and
commit as in [the CLI](../../tools/graphc/Snapshot.cpp). This is
additive composition only. Upgrades that change existing UUIDs require
a reviewed transaction or branch merge.

## Example

[The component demonstration](../../examples/components.py) builds two
independent programs. The producer's application writes a single line of
Base64. The library exports the group writer and includes its private
alphabet helper, both contracts, their tests and a proof request. The
consumer already has a verified CRLF writer. It imports the library and
discovers its callable UUID through MCP.

The new application wraps the encoded bytes at 76 characters per line,
following the [Base64 line limit in RFC 2045 §6.8](https://www.rfc-editor.org/rfc/rfc2045.html#section-6.8).
It adds CRLF after each nonempty line and accepts at most
`floor(16777216 / 78) * 57` input bytes. The fixed bound leaves room for
the final line in the 16 MiB output buffer. This is a byte transformation,
without MIME headers or input canonicalization. The library contracts
cover the two helpers. The consumer's outer loop has integration tests.

The example creates a temporary signing key on one machine and passes
the public pin directly to the second store. For separate systems use a
trusted channel for the pin and archive digest. Run the independent oracle
comparisons, including the capacity boundary, with the following command.

```sh
python3 tests/Integration/components_test.py --bin build/release --extended
```
