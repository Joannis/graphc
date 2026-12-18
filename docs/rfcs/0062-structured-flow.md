# RFC 0062 — Lexical blocks and checked exits

## Decision

Accept `graphc.flow/1` as an authoring form at the root of a function body.
The root is a `block` or `match`. Within it, expressions can nest either form.
Expand into the canonical expression language before deriving edges, checking
types, reviewing, storing or generating code. This keeps one semantics for
execution, proofs, merges and dependency tracking. Existing store, query,
artifact and worker versions keep their meanings.

`graph.describe` with topic `flow` returns a payload and the syntax. Batch
UUID aliases remain confined to reference positions. A local name follows
the record field label grammar. Reject shadowing within an active scope.
`["ref",name]` resolves the nearest declaration. Existing `local` indices
count only the explicit raw binders in `let`, `mut`, `try_alloc`, `fold`
and `each`. Expansion rebases those indices across hidden continuations.
Names never become semantic IDs. Read, patch and diagnose the expanded
body using its ordinary occurrence IDs. Retain the authoring input outside
the graph when preserving source names matters.

## Block evaluation

A block ends with exactly one `["return",expr]`. It returns to the
enclosing expression. Every earlier step scopes over the suffix of that
block, including early exits. Statements evaluate from left to right.

| Statement | Meaning |
| --- | --- |
| `["bind",name,expr]` | Evaluate once and bind the result in the suffix. |
| `["do",expr]` | Evaluate for effects. Normal ownership cleanup still applies. |
| `["require",test,failure]` | Evaluate failure and exit when test is false. |
| `["return_if",test,value]` | Evaluate value and exit when test is true. |
| `["try",name,expr]` | Continue with the ok payload. On error, reconstruct the enclosing concrete result with that error payload. |
| `["try",name,expr,onError]` | Evaluate onError with name bound to the error payload and exit. On success name holds the ok payload. |
| `["defer",cleanup]` | Run cleanup after evaluating the suffix. |
| `["using",name,acquire,cleanup]` | Bind acquire once. Run cleanup with name in scope after evaluating the suffix. |
| `["using",name,acquire,cleanup,failure]` | Require boolean cleanup. False replaces the pending return value with failure. |
| `["transaction",begin,commit,rollback,failure]` | Require boolean begin and commit. Commit when the suffix returns ok. |
| `["transaction",begin,commit,rollback,failure,success]` | Use a boolean predicate on `["outcome"]` in place of the ok test. |

A failed begin skips the suffix, commit and rollback and returns failure.
After a successful begin the suffix is evaluated exactly once. A failed
body runs rollback and preserves that body result. A failed commit runs
rollback and returns failure. Rollback's value is discarded. Use a
separate checked cleanup if a resource needs a fallible finalizer.
The graph selects a control path. Transaction isolation, durable writes
and rollback success depend on the bound service.

Cleanups run in reverse acquisition order for ordinary returns and checked
errors. They capture only bindings already in scope. Traps, process death,
resource limits or cancellation may prevent graph cleanup. Native
resource finalization at invocation teardown is a separate safeguard.

## Matching, ownership and budgets

`["match",expr,name,{"ok":yes,"error":no}]` binds only the active payload.
`["match",expr,{"enum":["a","b"]},{"a":x,"b":y}]` checks the full enum
domain, including singleton types. Reject missing or additional labels.
Evaluate the scrutinee once. A balanced decision tree keeps 64-way matches
within the expression depth bound. Each leaf is type checked, including
the statically unreachable arms of any user condition.

For a concrete owned function result, a direct binding or argument in
return position transfers ownership. Epilogues also transfer the pending
result and drop a replaced owner. Other transfers, including transfers into
arguments and results through unresolved shared layouts, use explicit
`move`. The existing ownership pass still checks moves, loans and branch
agreement and infers deterministic drops. Local or borrowed descriptors
cannot escape through a cleanup. Both the input and the elaborated program
are bounded. Repeated descriptors and duplicated failure expressions
share a 4 MiB expansion allowance per function. Ordinary type, operation,
text, slot and depth checks still apply.

## Effect inference

A new structured payload defaults to `"effects":"infer"`. Raw payloads can
request it explicitly. A body-only edit preserves the existing declaration.
When changing the boundary, send a complete payload and review the diff.
Declare direct external interfaces explicitly. Infer input, output and
memory operations, collection interfaces and the transitive requirements
of calls. A worklist solves the least fixed point for changed declarations
on the private edit fork, including cycles and forward calls. Existing
signatures are boundaries. Conflicting operation signatures are an error.
A batch may materialize at most 4 MiB of inherited interface descriptors.

The preview includes `inferred` keyed by UUID. The review binds the concrete
result. Applying the review repeats inference and normal validation. A
failed expansion, signature conflict, type error or policy failure leaves
the draft untouched. Inference cannot supply a grant, change a protected
contract or establish a proof. Alpha renaming alone produces identical
canonical bodies and leaves revision keys unchanged.

`api.flow` covers the transaction paths with ordered observable traces,
exhaustiveness, name capture, owner exits, rejected uses after transfer,
forward and recursive calls, conflicting requirements, denied calls, review
replay and a warm versus uncached verification comparison.
