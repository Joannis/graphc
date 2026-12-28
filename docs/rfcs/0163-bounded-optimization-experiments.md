# RFC 0163 — Bounded optimization experiments

An operator opts in with an absolute experiment journal path. The default has
no experiment compute. The journal stores versioned experiment records under
`graphc.experiment/1` in a separate SQLite file and uses the existing GraphC
journal compare-and-swap and crash recovery. It grants no graph write, release,
adapter, or external provider authority. Removing the launch option pauses
experiments. An operator can back up or remove the separate journal to discard
attempt history and proposals. Normal graph stores need no migration.

An experiment identifies a committed snapshot with its local number and
canonical digest, a reviewed launch-policy budget, one optional existing
candidate function, and explicit runtime limits. The selected budget must
include a bounded pure-value workload. Starting an unchanged attempt returns
the existing record. Changing the graph, chosen candidate, budget, operator
policy or environment creates a different identity. Attempts retain timed
observations and reasons for declining a proposal. Evidence and changes are
scoped to the pinned snapshot. Review and application remain separate graph
operations.

A local client may drive `start`, `advance`, `pause`, `resume`, `cancel` and
`status`. Each `advance` requests one bounded step. The driver can yield
between calls. A running record has a deadline and claim token; a competing
transition invalidates that claim. Once expired, the step can be retried after
process loss. An interrupted or cancelled step can record no proposed graph
changes. Timing use, verification and solver work stay within the worker and
launch limits. The foreground broker may use request cancellation and an
independent approval flow remains necessary.

An advance verifies the baseline function and its existing obligations, then
profiles equivalent candidates on the same inputs through the existing
isolated runner. The existing optimizer derives and rechecks the proposal on
its detached snapshot. Candidate admission also requires the reviewed budget
on the detached candidate, and matching direct regression tests. Incorrect,
slower, noisy or unsupported results retain their rejection reason. An
accepted experiment returns changes for ordinary preview and human review.
No experiment updates a graph branch or changes accepted behavior. A later
commit must independently satisfy the normal operator policy.

MCP admits an explicit advance behind queued foreground requests on the
ordered lane. Once running, one bounded phase keeps its worker budget until
it finishes, reaches its deadline, or is cancelled. An additional advance
requires a new client call. Stop or pause can also be requested through a
separate connection to the same journal.

An expiring journal-wide execution slot limits advances to one active attempt
across connections using that journal. A busy advance leaves its proposal
pending or returns the current receipt. An expired slot can be reclaimed after
a crash. Other journals configured by the operator have their own budgets.
