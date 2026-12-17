# 0019 — Extracting a function

Accepted. This adds an agent operation using existing function and call semantics.

## Operation

`graph.extract` takes a transaction, function UUID, `if_revision`, helper
`name` and either a `path` or an [`expression_id`](0042-expression-identities.md).
It chooses a fresh UUID unless given a `helper_id`.
The site must be a typed expression in the inspected revision. The transformation
creates a helper and replaces that site with a call. It does both in a fork of
the transaction, subject to normal authorization, edge derivation and type
checks. Either both changes enter the draft or neither does.

With `preview: true`, the server returns the candidate summaries and digest
without replacing the draft. The local query cache can retain type checks.
The analysis and staging counters describe these two passes separately. Reuse
the returned helper UUID when staging a reviewed proposal. The existing
transaction boundary still governs visibility and concurrent publication.

## Binding rules

Consider the subtree as a new expression, initially with no local bindings.
Count one binding inside a let body and two inside a fold step. Retain references
to these internal bindings. For an index at least as large as the binding count,
subtract that count to identify the local at the original call site. Turn
references to outer locals and original parameters into helper parameters.
Capture each once, first parameters in ascending order, then outer locals in
ascending index order. Leave literal data untouched. Infer the result from
the selected expression and require only effects used directly or by a callee.
Reject captures beyond the normal signature limits.

Only reads of existing immutable values become arguments. A guard, call or
conditional inside the subtree stays there. The replacement call executes at
the original site. To account for the extra frame, sum the longest chain of
callers ending at the subject, one helper, and the longest callee chain within
the subtree. Include both branches. Reject cycles on those paths and bounds
over 256, even if a particular input would take a shorter path. This bound
applies to the inspected snapshot. Execution time, resource use and the UUID
reported by a guard inside a moved expression can change.

## Verification

A new function introduces a verification boundary. Report the number of
contracts directly on the caller. Their assumptions may need a protected
specification edit, including removal of assumptions for calls now confined
to the new helper. The operation never modifies an existing test, contract
or proof. Existing assertion protection still applies. A caller with an
incomplete assumption list cannot obtain a new proof. A successful preview
establishes that the edit can be staged. It establishes no theorem about the
program and grants no exemption from publication policy.
