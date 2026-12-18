# 0038 — Session-specific tool catalogs

An agent that only inspects dependencies can use three small schemas.
Advertising the entire authoring interface on that connection also costs
tokens for mutation, compilation, execution and verification tools. Let the
launcher choose the catalog before accepting any requests.

## Interface

`graph-mcp --tools graph.search,graph.query,graph.dependencies` accepts
one comma-separated list of exact names. Reject empty, repeated and unknown
names before opening the store. Omission selects the entire catalog.
C++ callers can set `SessionOptions::tools` to a `ToolSelection` and inspect
`session.selection().catalog()`. A selection stays fixed for that session.
Ordering follows the shared method registry, independent of input order.

MCP advertises selected tools and treats any unselected name as an unknown
tool. Native dispatch rejects a disabled operation with `operation`.
On the 2026-07-28 protocol, both
[`server/discover`](https://modelcontextprotocol.io/specification/2026-07-28/server/discover)
and `tools/list` carry the same `cacheScope` and `ttlMs` fields. The launcher
selection affects both the instructions and the schemas. Clients such as
Codex validate discovery before requesting the tool list. A selected
catalog gets a private scope and zero time to live. This marks it
immediately stale as defined by the
[MCP caching rules](https://modelcontextprotocol.io/specification/2026-07-28/server/utilities/caching).
The full catalog retains its 60-second private hint. This choice never
caches the results of a tool invocation. Legacy `initialize` and `tools/list`
omit both fields. The hints implement the existing protocol
and leave GraphC query keys, graph formats and permissions unchanged.

## Client discovery hints

For both MCP handshakes the server recommends MCP for GraphC operations.
Keep discovery and application guidance in the first 512 characters of
the full server instructions so [Codex](https://learn.chatgpt.com/docs/extend/mcp?surface=cli)
can use it when selecting tools. A restricted session must omit examples
that might refer to unavailable methods.
After filtering by the launcher's selection, `tools/list` adds
`"_meta": {"anthropic/alwaysLoad": true}` to `graph.describe` and `graph.search`
when present. This [Claude Code hint](https://code.claude.com/docs/en/mcp#mark-a-tool-to-load-upfront-or-stay-deferred)
lets the client offer syntax help and node lookup without loading the entire
catalog. Clients can ignore the hint. It grants no permissions and leaves
the shared method names, schemas, dispatch and wire version unchanged.

## Composed operations

- Selecting `graph.batch` or `graph.preview` requires at least one of
  `graph.create`, `graph.mutate`, `graph.add_test`, or `graph.remove`.
  Only selected change names appear in their input schemas. Check each
  nested action before applying it to the private fork. A denied operation
  discards the entire attempted batch.
- `graph.stage_review` requires both `graph.preview` and `graph.batch`
  for batch reviews. [RFC 0045](0045-structural-refactoring.md) also
  allows selecting it with `graph.refactor` for refactoring reviews.
  It replays the reviewed changes through the same checks.
- `graph.extract` requires both `graph.create` and `graph.mutate`, which
  are its two underlying edits.

This limits operation names. The launcher must still consider everything
each operation can do. For example, `graph.create` can construct test
nodes, `graph.fixture` stores constants, `graph.merge` can change bindings,
and publication can execute tests. Even discovery may update local caches.
Use the specification permission and publication policy to control semantic
changes. A reduced catalog does not grant filesystem isolation or restrict
a caller that can start a different process against the store.
