# RFC 0007 — Agent transactions, merge and evidence inspection

A session retains explicit transaction handles over an immutable base. Edits fork the
current draft using shared bindings and copy on write. Validate references, permissions
and changed executable inputs before replacing the draft. A failed operation leaves
the previous view intact. Verification on a draft may populate the local cache. Other
snapshots can only use that work after validating their own complete inputs.

Protect specifications relative to the preceding draft **and** the committed base.
The agent may add a new obligation but cannot subsequently erase or weaken it without
specification access. Publication always uses the launcher's policy, even if an agent
asked to inspect another policy. The final head comparison is in the SQLite transaction.

A branch starts at one committed snapshot. Three-way merge uses the newest common
ancestor and compares a node's revision plus metadata. Apply a source-only edit, keep
a target-only edit, or accept identical edits. Divergent changes to the same UUID
produce a conflict without staging any changes. References are revalidated afterward.
The initial history is single-parent. Repeated merges may conservatively conflict.
No attempt is made to reconcile subexpressions or prove that two edits are equivalent.

`graph.branches` reads all current heads and digests in one SQL statement.
Each page reflects the state when requested. Concurrent branch creation can
shift page offsets. Review a source by its local commit number and pass that
number as `if_source` to `graph.merge`. A different head, even a metadata-only
edit, produces a conflict before staging. Once selected, the source commit is
immutable. The merge result identifies it as `source_commit`. A later source
edit does not change the draft. Publication still compares the target head
to the draft's original base.

A semantic diff compares local fingerprints, test and contract membership and metadata.
Changes to commitments carry a possible-weakening marker. This is a review signal,
not an implication proof. Lookup-only engines on each view compare evidence keys
including for unchanged obligations. They never run a missing query. Established
evidence can include a recorded failure, so consumers must inspect its status.
The evidence comparison reflects currently available cache records rather than a
timestamped history of when each result first became available.

The API limits response pages and verbose statistics show at most 100 executed IDs
per query. The current storage snapshot and several response paths still materialize
all nodes locally. The API bounds returned data, not the cost of those traversals.

## Scoped checks

The additive `id` selector on verification and counterexample calls selects a
function's own obligations or one test, contract or proof. Transitive reads still
flow through the normal query engine. A function check includes proof requests
that point to its contracts. A scoped check carries a target and makes no global
policy claim. Supplying an explicit policy with a target is an error. Publication
always resolves a complete snapshot independent of prior targeted work.

`graph.evidence` uses lookup-only engines and only inspects the requested page.
It can compare a committed baseline with a draft without running verification.
A stale record exposes a previous key, never a current successful status.

## Wire discovery and delivery

The read-only `graph.describe` method is available without a snapshot. It uses
the native node builders for valid example payloads. The example topic yields a
batch for an empty store. The policy topic exposes active settings without
worker paths, credentials or other server state. CLI tool discovery can select
one schema. MCP retains standard tool discovery.

The [MCP tools specification](https://modelcontextprotocol.io/specification/2026-07-28/server/tools)
recommends providing text alongside structured results for compatibility. Keep
that default. Operators with clients known to consume structured results may opt
out of the duplicate payload. The wire response still includes the content array.

For version 2026-07-28, mark the static `tools/list` response private and fresh
for one minute. This allows clients to reuse schema discovery in the same access
context, with a short lifetime across upgrades. The official SDK rejects the
modern catalog if either cache field is absent. Legacy initialization keeps
the old wire shape. Tool calls themselves get no transport cache hints.

The CLI and MCP launcher expose one-shot JSON help without opening a store.
Reject empty and option-like arguments in filesystem positions. A missing
output path or branch must never absorb a control flag such as `--no-cache`.
Use an explicit relative path or the `--branch=NAME` form to disambiguate
leading dashes. This does not restrict the names stored in the graph.
