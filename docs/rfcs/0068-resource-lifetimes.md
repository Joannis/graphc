# RFC 0068 — Checked native tickets and scoped service leases

## Decision

Refine the native handle of [RFC 0060](0060-native-package-bindings.md)
with a resource domain, ticket identity, lifetime and abstract state at
application review and native link. The wire record still has two u64
fields, generation and nonce. Matching the record layout gives no authority
to use a handle. The verifier derives authority from a creation site or an
explicit retain. A borrow uses the first argument for the duration of a call.

## Contract

Existing create, borrow and release declarations default to owned tickets,
with no state precondition. An operation can pin an additional protocol
inside its ownership declaration.

```json
{"mode":"create","resource":"connection",
 "protocol":{"format":"graphc.resource/1",
             "rules":{"lifetime":"shared","to":"idle"}}}
```

| Mode | Allowed rule fields | Meaning |
| --- | --- | --- |
| create | lifetime, to | Issue owned, shared or lease ticket and optionally set initial state. |
| borrow | from, to | Check pre-state and optionally change the state of all aliases on normal return. |
| borrow | from, retain=true | Unary handle to handle. Issue a new ticket to an existing shared owner. Declare random.read for the fresh nonce. |
| release | from, discard=true (optional) | Consume one ticket. Discard requires a lease and prevents transfer to the pool. |

State names are labels. Rules are nonempty. Omitted from accepts every
state. Omitted to preserves state on borrow. A transition applies even
when a provider returns an ordinary error value. Model uncertain results
conservatively. The checker cannot infer a reset from a Boolean result.

For direct operator bindings, `graphc.resource-links/1` extends
`graphc.native-links/2` with a required protocols object keyed by operation.
An empty object requests default checking. An example mapping follows.

```json
{"pool.acquire":{"lifetime":"lease","to":"clean"},
 "pool.query":{"from":"clean","to":"dirty"},
 "pool.reset":{"from":"dirty","to":"clean"},
 "pool.release":{"from":"clean"},
 "pool.discard":{"discard":true}}
```

Application adapter files may supply the same protocols field. A package
must declare its own rules. Operators cannot add or replace package rules.
No operation grants follow from a lifetime declaration.

## Analysis and reuse

Application preview and test check reachable package ownership under
the host ceiling of 64 tickets. The package_resources_checked flag reports
whether this pass ran. The final native application build checks selected
contracts and the operator's actual max_resources. Legacy database links
without explicit or pinned rules retain runtime-only checking. A pinned
rule enables analysis of the entire linked program.

Walk typed expressions in evaluation order. Track each live ticket by
adapter (package at review), resource label, shared group and state. A
local alias preserves the ticket. Follow helper calls with their actual
tickets. Reject stale aliases, fabrication at a resource use, projection,
storage, entry return, unconsumed tickets and excessive simultaneous
owners. Branches must agree on live tickets, states and result identity.
Loop bodies must preserve the entering live set and state. Reject unknown
flows, including recursion in analyzed calls, depth above 256 or more than
250000 expression visits. This intentionally rejects some safe programs,
including branches that return independently acquired tickets.
Composition leaves protocol-dependent ownership unresolved until checked
against a concrete graph.

A checked link records effective protocols and existing binding inputs in
`graphc.resource-resolution/1` under the resource-resolution/1 digest
domain. Recheck on every link, including a warm build. The graph store,
ordinary compiled unit keys, replay and worker ABI are unchanged. The
protocol is part of the package contract and lock. Flow expansion produces
existing typed expressions. No cached query substitutes for lifetime review.

## Cleanup and pooling

Extend [structured flow](0062-structured-flow.md) with
`["lease",name,acquire,reusable,release,discard]`. Bind the acquisition,
evaluate the suffix once, then evaluate reusable with `["outcome"]` bound
to its result. Execute exactly one of the two same-typed finalizers and
return the suffix result. As with using, nested scopes unwind in reverse
order on checked exits. A trap or forced termination can skip cleanup.

The standalone host counts distinct live tickets. Release invalidates
one generation immediately. Last release destroys the object once.
Automatic teardown drops remaining tickets in reverse issuance order.
A native destructor has no error channel. When flush or commit can fail,
make it a separate checked operation before release.

A service may select one zero-argument lease creator, with one live lease
at a time and at most one idle descriptor per worker slot. During creation
`graphc_lease_take()` transfers the idle descriptor or returns −1. The
adapter owns it from that point. During explicit release the destructor
may offer a reset descriptor with `graphc_lease_offer(fd)`. Only a return
of 1 transfers it. Otherwise close it. Discard and implicit teardown refuse
offers. The supervisor closes its copy after fork and the child closes
sibling idle descriptors. The child sends the idle descriptor back via
SCM_RIGHTS on its private completion socket. Drop on cancellation, abnormal
exit, invalid reply, failed commit or shutdown. Legacy services keep pipes.

Only use this for descriptors whose complete reusable state survives the
transfer. In-process TLS, database objects and pointers cannot cross the
process boundary. The adapter must validate health, clear session state,
handle stale peers and close failed acquisitions. The pure std.resource
predicates reason about supplied flags and counts. Neither their proofs
nor transcript replay verify the native implementation or external state.

## Validation

The resource_lifetimes acceptance test uses real descriptors and a local
socket peer, a timed-out child, scoped early exits, shared references,
protocol changes on warm and fresh builds, package preview and a locked
application. Check the acceptance test under both dev and sanitize.
