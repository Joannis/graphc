# RFC 0067 — Forward native dependencies through GraphC packages

## Decision

A GraphC library can implement an application protocol over a lower-level
native package. For example, an HTTP client can construct and validate
messages in the graph and call a TCP package for transport. The HTTP
package has no socket adapter and cannot grant network access. Its callers
still need to see the transport's targets, effects, argument bounds,
resource ownership and trust assumptions.

Use a distinct manifest shape for this case.

```json
{
  "format":"graphc.package/5",
  "name":"http.client",
  "version":"1.0.0",
  "module":"923601e6-1131-4af1-90e0-12684d21d0cb",
  "dependencies":{"net.tcp":"^1.0.0"},
  "native_dependency":"net.tcp"
}
```

Require one declared direct native dependency. Permit ordinary pure
dependencies too. The provider owns its registered operations. Any
additional native provider, direct external call in the wrapper, chain
of forwarding declarations or unused provider fails validation. A
forwarding manifest cannot declare an adapter or transport or serve as
a source application descriptor.

## Enforcement

* During workspace assembly, derive native applicability for exports
  with external capabilities from the selected provider's exact contract.
  Preserve normal pure applicability for functions without such calls.
  Expose the provider name in package and trust summaries.
* Pack and validate installations against the resolved graph. Check
  every local function for direct external sites. Inspect capability-bearing
  cross-package calls and require the selected provider as the callee
  owner. Check each interface including buffer bounds. Also require the
  ordinary public import pin, dependency membership and per-release tests.
  Every native applicability record in the wrapper must exactly match
  the selected contract. Verifying a bare bundle cannot establish these
  cross-package facts.
* Retain native site validation during linking. A binding names the
  provider's exact release. No local wrapper object can implement a
  forwarded call. Check sites against the actual owner even if the
  application imports only the wrapper. Keep provider execution in the
  worker unavailable for native calls. Replays use the same validated
  signatures as ordinary test and execution requests.

## Identity and reuse

Encode these artifacts as `graphc.bundle/7`. The provider contract is
included in the wrapper's semantic records. Changes to its assumptions
or option kinds require rebuilding the affected wrapper. Implementation
changes that preserve the boundary and public interface can reuse its
graph evidence subject to the existing upgrade and verification policy.
The portable lock pins both releases independently. The provider's
receipt and the executable link remain separate from the graph cache.
This requires no additional query domain, worker operation or store
migration. Existing v1 through v4 manifests and v1 through v6 bundles
keep their meanings.

## Validation

`api.workspace` exercises packaging, audit, installation, execution and
worker replay of a forwarded operation. Negative cases cover undeclared
and unused providers, a copied call site and a conflicting contract.
Live protocol fixtures use distinct standalone processes with scoped
grants. A transcript demonstrates one observed exchange. It provides
no proof of the network, remote peer or general protocol correctness.
