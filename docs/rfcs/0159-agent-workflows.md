# RFC 0159 — Pinned agent workflows and bounded context

`graph.workflow` provides version 1 of the agent response format. The
workflow names are `overview`, `discover`, `specify`, `implement`, `modify`,
[`repair`](0165-compact-repair-workflow.md), `impact`, `verify`, `optimize`
and `release`. Every operation except overview
requires a committed snapshot number or a transaction and its current
semantic revision. Inspect the returned launch requirements separately
from proposed requirements. The operation cannot grant access, stage edits,
commit, sign or deploy. Existing tools keep their schemas and semantics.

A discovery request uses an exact local function name or UUID, a typed
interface, permitted effects and known answers. A name guides retrieval.
Every candidate must satisfy the typed contract and the examples. These
observations justify reuse on those inputs only. For typed implication,
target evidence and checked resource restrictions, use the semantic-library
request. Consider local implementations before standard library entries and
then other installed packages. Check the current package lock. Do not fetch
sources on behalf of an agent. When multiple candidates qualify at the same
priority, return their identities and wait for an explicit choice.

Specify, implement and modify return actionable missing fields or a regular
graph preview. Supply explicit GraphC changes to provide missing behavior.
Supply known answers to propose stable test bindings on a selected existing
function. An identical request produces the same test UUIDs. An incompatible
binding at one of these UUIDs stops the workflow. Review and stage using
`graph.stage_review`, then use ordinary verification and `graph.commit`.
A preview only checks structure and impact. Release planning always checks
the committed source through the ordinary release operation and issues no
publication authority.

`graph.context` emits version 1 of a ranked context page for a committed
snapshot. A continuation pins the request, committed snapshot and launch
policy. The cursor is an opaque replay locator and confers no authority.
Global requirements, scoped rules and attached contract statements precede
advisory rows. Advisory rows include callers, dependencies, tests and cached
evidence. Source bodies require explicit opt-in. The budget counts UTF-8 bytes
conservatively as one unit each, including both MCP JSON result renderings
and 128 bytes of transport allowance. MCP limits this tool's encoded request
ID to 64 bytes so the allowance covers the response envelope. An unavailable
tokenizer is identified as such. The result reserves space for omissions and identifies when required
context remains. An oversized item cannot be skipped by advancing the cursor.
A budget below the minimum transport reservation receives a range diagnostic.

No stored graph, query, package or release encoding changes in this RFC.
Rolling back these tools removes their discovery and continuation endpoints.
Reviewed drafts and stable test bindings remain ordinary GraphC objects.
