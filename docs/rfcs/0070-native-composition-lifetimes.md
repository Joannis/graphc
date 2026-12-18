# RFC 0070 — Check resource lifetimes in semantic composition

## Decision

When a native selection uses a [resource protocol](0068-resource-lifetimes.md),
`stdlib.compose` must check its actual typed wrapper before returning
a compatible transaction. Use the same ownership analysis as an
[application](0065-application-projects.md). Recompute it when revalidating
the resolution, even if every query result was cached.

A generated schedule can call a higher-level helper that opens, borrows
and releases several tickets. It may also pass one ticket from a creator
through a sequence of state changes. A shared record layout, operation
name or descriptive effect list cannot establish these flows.

## Boundary

Require an installed release for each native site in a checked schedule.
Walk through [forwarders](0067-forwarded-native-contracts.md) to the
actual operation owner. Include all reachable imports, even if just one
selected operation introduces a rule. Reject unpinned sites, state or
lifetime violations, and unclosed handles at entry return. Treat an
unresolved flow as an obligation. Report `native_ownership` with its
specific reason and diagnostics, and return no changes.

A successful checked proposal reports `package_resources_checked`.
Use the maximum host ticket count for planning. Recheck the operator's
actual ceiling, target, grants and adapter identity at link. A planned
wrapper is a standalone invocation and cannot acquire a service lease.
Service applications can check a lease in their concrete step graph.
Offline replay still exercises a supplied recording. It establishes no
resource lifetime on the host.

Preserve the legacy direct-call analysis for selections without any
protocol. Legacy database links can rely on implicit teardown. Application
projects check their package resources even under the default owned
rules.

## Identity and reuse

Package pins, graph bodies, semantic applicability and the selected
implementation already identify the inputs. A link using both typed
launcher options and a lifetime protocol records both in a
`graphc.resource-resolution/1` receipt. Use the resource digest domain.
A typed option alone retains `graphc.native-resolution/3`.
The checker executes outside cached queries and never caches an ownership
decision as a proof. There is no change to the graph schema, manifest
encoding, query keys, transcript or worker ABI.

## Validation

`acceptance.resource_lifetimes` checks a three-operation MCP composition,
its saved resolution and worker replay. It rejects a leaked ticket,
invalid order, repeated transition, stale alias and handle escape.
`acceptance.native_bindings` checks the legacy behavior. Package tests
exercise an owned SQLite statement scope and a TCP stream through both
direct calls and a forwarded protocol.
