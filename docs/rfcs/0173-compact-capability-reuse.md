# RFC 0173 — Compact capability reuse

Use `graph.workflow` with `intent: "discover"` or `"implement"` and
`request.capability` to resolve an exact, case-sensitive semantic-library
key. The request names concrete GraphC `input` or `params` and `output`
types. Missing fields are returned by name. An omitted `effects` field
permits pure operations. The shorthand `"memory"` allows only
`memory.read`, `memory.write` and `heap.allocate`. An explicit list uses
the ordinary semantic effect names. Existing target, size, resource and
evidence constraints use the same matcher as `stdlib.find`.

Resolve only public direct exports from the pinned package lock and
implementations registered in the same graph. Check the exact snapshot,
or draft plus revision, before discovery. Consider eligible local
implementations, then the standard library, then other directly installed
packages. A tier with multiple eligible subjects needs a selection.
An explicitly supplied `id` disambiguates a subject or implementation
and still needs to satisfy every requirement. An oversized equal-priority
set needs a tighter request or explicit selection. Do not fetch a package,
authorize external providers, or choose a target profile for the host.

A known answer establishes an observation for its given arguments and
output. If no examples are supplied, require a checked contract that
implies the requested semantics. A capability name and typed connection
alone do not establish behavior. Known-answer checks use the ordinary
isolated worker and require a matching native target. A rejection includes
a small set of bounded reason codes. Existing subscription and launch
constraints apply throughout. Discovery requires `stdlib.find`. Execution
and previews require their respective tools.

A successful `graphc.workflow/1` reply identifies the source view and
policy, selected function revision and evidence scope. The pinned view
also pins the registered implementation and validated lock used for the match.
For `implement`, uncovered examples use the existing graph preview and
return the candidate and review digests, the proposed test UUIDs and
a bounded impact summary. The caller stages and verifies this
preview through the ordinary tools. A repeated request for the same view
reuses stable test UUIDs. Already attached matching unit tests do not
generate duplicates.

The shorthand adds a request form and a bounded response projection.
The existing nested `request.semantic` and local name/known-answer forms
retain their response layouts. Stored graph, package, query and review
identities do not change. Use the existing discovery and inspection tools
for full evidence and package details.
