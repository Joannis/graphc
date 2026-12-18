@AGENTS.md

## Working with GraphC programs

Prefer the connected `graphc` MCP server for inspecting, editing, verifying
and running a GraphC program. Use `graph.describe` for syntax and examples
and `graph.search` to find nodes. For deferred tools, use ToolSearch with
the full name, for example `select:mcp__graphc__graph_query` or
`select:mcp__graphc__stdlib_find`. Keep dotted names such as `graph.create`
inside batch arguments.

Keep a draft and its `tx` on one connection. Use the CLI for explicit
requests, CLI tests and tasks without an MCP equivalent such as `graphc init`
or linking an executable. If the server is unavailable, explain why before
falling back. Report a project mismatch or permission denial instead of
working around it.

Read [resource lifetime guidance](docs/agents.md#manage-native-resources)
before wiring native handles. Use scoped cleanup and check the locked
application with its operator-approved links before relying on a lifetime.

For checked applications run `graph.app_obligations` during construction.
Inspect [the rules](docs/agents.md#check-application-obligations) before
changing a policy. Keep package pins and operator approvals intact.
