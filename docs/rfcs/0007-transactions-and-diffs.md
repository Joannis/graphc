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
