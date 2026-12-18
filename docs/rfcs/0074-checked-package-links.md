# RFC 0074 — Operator approval of checked package links

## Motivation

An application may use a versioned package whose native ABI and resource
protocol predate [checked operations](0072-application-obligations.md).
The application author can propose rules for it. Linking needs independent
approval of those exact assumptions. A database statement can step more
than once and an upgraded connection can send several frames. Such calls
can have irreversible effects. Their repetition gives no evidence that
retrying a failed operation would be safe.

## Decision

* A checked source application can use `graphc.adapters/2`. It has the
  [ordinary approval](0065-application-projects.md) fields and a mandatory
  `policy` digest. Inspect the graph, installed contracts and merged rules
  before approving the `semantic_obligations.policy` reported by
  `graphc obligations`. The digest covers the entire effective
  `graphc.obligations/1` policy, including any inherited pins. It does not
  grant access to native code. Continue to pin the adapter sources,
  packages, libraries, call ceilings, resources and transport separately.
* The resulting `graphc.obligation-links/1` document has the six
  `graphc.resource-links/1` fields, including an explicit protocols map,
  plus the entry UUID, the approved policy digest and the full effective
  obligations document. A launcher may supply this document directly.
  The source application must be checked and match it exactly. At a
  detached snapshot link, reevaluate that policy on the selected typed
  entry. Always recheck the native sites and lifetime protocol. Replaying a
  build receipt or a test alone does not establish these conditions.
* Only operations belonging to an installed, exactly pinned native package
  can receive a supplemental rule. A direct native site still needs its
  rule in the operator's ABI contract. A package rule always wins and a
  mismatch is an error. Application code alone never supplies trust.
  Earlier link formats keep their previous behavior, including refusal of
  checked operations in legacy database builds.
* A checked link of this kind produces `graphc.obligation-resolution/2`
  in digest domain `obligation-resolution/2`. The receipt includes the
  policy, its digest, the supplemented operation names and the effective
  resource protocols. The policy and supplemental approvals affect link
  identity. No graph, type query, compiled unit or worker protocol changes.

## Several writes to a live resource

Use `graphc.operation/2` for a `protocol_write` with a positive `max_calls`
bound up to 256 and a `use` on a native resource. For example, a client
can send one upgrade request, one message and one close frame.

```json
{"format":"graphc.operation/2","effect":"protocol_write","max_calls":3,
 "use":{"kind":"Stream","from":"open"}}
```

The operation must borrow a native handle. It cannot start or finish a
ticket, declare a retry policy, run inside a live transaction obligation
or use a task, queue or transaction as its target. The path bound counts
every call, including calls in helpers and bounded loops. The runtime
grant remains an independent ceiling. Neither check proves that calls
carry distinct messages or that any external data was committed. Protocol
authors are responsible for handling partial progress and failure.
Ordinary one-shot irreversible operations retain the default single
attempt rule. Existing `graphc.operation/1` policies never acquire
permission to make additional writes.

## Trust boundary

The operator selects a local approval or object document. Treat it as
trusted launcher input, just like paths to object files. An agent editing
a graph cannot choose those inputs through an MCP request. For reproducible
deployment retain the lock, policy, build receipt and target-specific
adapter inputs. A package or application may be independently updated
between builds. Check the review digest before publishing a selection.
