# RFC 0145 — Require failure handling on every call path

## Decision

After ownership checking, check the typed body for pending failures.
Apply the same analysis to detached function bodies. A rejected body
reports `unchecked_result` with its function and expression site before
verification, publication or execution. This applies to every caller,
including source projects without an application policy. A policy can
require additional checks on operations, paths and lifetime transitions.

For example, the following caller returns a payload only after checking
the particular call that produced it.

```json
["block",
  ["try", "score", ["call", "$lookup", ["arg", 0]]],
  ["return", ["ok", "i64", ["add", ["ref", "score"], 1]]]]
```

A direct return of the original Result is also propagation. A call to a
function with a Result parameter transfers the obligation to its checked
body. Only an explicit guard, branch, assertion or propagation can consume
an observation. Loading the tag into an unused local does nothing. A
source `ignore_result` records a justified explicit decision and requires
the pre-existing nonblank explanation. A worker assertion can still trap.
Its failed path establishes no guarantees about cleanup or recovery.

## Analysis

Track each Result input, call returning a Result, typed provider Result
and annotated call separately. For a `failure: "false"` return, success
is true. For `failure: "status"` or `"error"`, the named i64 field must
equal zero before any other field may be read. An owned, zero-length
buffer on a failed path carries no accessible payload. Neither a name
suffix nor a plausible default value establishes success.

A local alias keeps its origin. Repeating the same expression allocates
a distinct origin. A projected Result payload can itself be a Result.
Aliases of that nested observation share a fresh handling obligation.
A projection checked on one arm alone cannot establish the nested
variant after a join, even if another projection uses the same alias.
A tagged record cannot cross an unannotated boundary until its status
is known to be successful. A predicate identifies the origins it tests and what
each branch proves. Conjunction and disjunction respect eager evaluation.
Only the true branch of a conjunction proves both operands true. Only the
false branch of a disjunction proves both false. On a join, an unchecked
path keeps an obligation pending and incompatible refinements lose their
variant information. A returned conditional can carry a pending obligation
into its consumer. Loop checking includes the empty traversal and an
arbitrary backedge, including a fallible step with a constructor seed.
Branch and loop joins preserve whether a true Boolean implies success.
The pass rejects unsupported transfers and excessive traversal costs.
It can conservatively reject code that would require a theorem about the
program to establish safe use.

Constructed literals introduce no provider observation. Direct projection
of an unchecked raw Result argument remains an explicit checked force,
subject to the existing worker variant trap. A projected call result needs
a matching guard even if the caller believes the call always succeeds.
The pass checks handling. It cannot prove a fallback is the user's desired
behavior or a foreign implementation always tells the truth.

## Checked inline wrappers

Where a provider returns a raw code or buffer, the provider has no typed
error tag. Trace uses backwards from the wrapper's guards, error arm and
tagged return. Intersect the two arms of a branch. A check inside a loop
alone cannot discharge a reply obtained outside it, because the loop can
run zero times. Reject a wrapper that discards the raw reply or places it
directly in an unconditional success payload. A GraphC helper may decode
the reply and return a checked outcome. An already typed provider Result
uses the ordinary Result checks.

This is a structural check of where the reply goes. It cannot establish
the truth of a foreign return convention, the completeness of a decoder
or the intent of a fallback. Those still require the reviewed interface,
tests or independent evidence. The binding requires exact forwarding for
resource creation and release. A total operation needs its own explicit
justification under [RFC 0143](0143-inline-native-wrappers.md).

## Cleanup and transactions

A `using` or `lease` failure handler may inspect the original outcome.
For an owning return, the first reference in the handler causes lowering
to introduce a fresh local holding the saved owner. The normal ownership
checker requires one move or drop on every path. An unused owner is
dropped before evaluating the replacement, preserving prior behavior.

The extended transaction form is
`["transaction", beginOK, commitOK, rollbackOK, failure, successTest, rollbackFailure]`.
The final arm requires a Boolean rollback result. A false result returns
the explicit rollback failure. In particular a business rejection may
be superseded by an inability to roll back. Commit and rollback each
have one site and a failed begin never starts the protected body.
The five- and six-element forms remain available where rollback has no
pending failure. A checked fallible rollback cannot be implicitly dropped.

## Discovery and incremental verification

Semantic summaries include the failure convention. A composed wrapper
retains the selected return step's convention. A rejected candidate can
leave a structured obligation while search explores another route.
Type query 15 includes this pass. Library resolution query 7 covers
the selected status convention. The existing signature dependency
invalidates a caller when a new annotation is introduced. Tests compare
the rejection and repaired objects on warm and cache-disabled paths,
including aliases, partial branches, failed cleanup and loop accumulators.
