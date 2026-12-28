# RFC 0161 — Local function claims and reviewed integration

A claim reserves an existing local function on one branch for an explicitly
identified owner. `graph.claim` takes the branch name (default `main`), the
function UUID, an owner, an observed commit (`if_base`), a request ID and a
lifetime from 1 to 300,000 milliseconds. The operation compares the commit
under the store writer lock. It returns an opaque fence token and an absolute
expiration in Unix milliseconds. `graph.claim_renew` and `graph.claim_release`
require the same owner, function and token. Renewals reset the lifetime from
the moment of the write. Acquire and renew requests may be replayed for one
hour with the same owner and request ID and identical arguments. An expired
or superseded replay never issues a new fence. A repeated release of the
same current token succeeds. The number of active claims and retained
receipts is bounded. An expired or released claim admits another owner.

An agent can attach up to sixteen fences with `graph.begin`'s `claims` array.
Each element supplies `id`, `owner` and `claim`. A fenced transaction can
change only its claimed functions and directly attached obligations. It
retains its fences on private forks. A valid fence may be attached to a
new transaction after a disjoint branch advance if the claimed function
revision remains the one observed at acquisition. A live claim also blocks
an unfenced transaction from changing that function or its obligations.
Staging checks against the current fences. Publication checks again in the
same SQLite write transaction as the head compare-and-swap. Neither a
failed edit nor a conflict can advance the branch. A fence is scheduling
state and grants no specification, launch or native resource authority.
The store clock is the local machine's UTC clock. Keep it synchronized and
nondecreasing while coordinating clients. Replacing a fence permanently
invalidates the old token even if the clock changes.

`graph.work` takes a pinned commit and up to 64 local function IDs and returns
stable groups whose dependency closures intersect. Schedule distinct groups
independently. The groups are a conservative planning aid. Ownership data is
included from the selected branch (`work_branch`, default `main`) only when
its current head is the requested commit. The planner uses no hosted service
and performs no compilation or execution.

`graph.merge_preview` and `graph.merge_reviewed` pin a source branch commit,
the destination draft's base and its current snapshot digest. Preview
returns an exact review digest without staging. The reviewed operation
recomputes the candidate, compares that digest and checks the launch policy
before staging the result. Across different bindings, a changed dependency
or shared requirement intersecting both edits returns a structured conflict.
This deliberately leaves semantically coupled edits for explicit integration.
The exact candidate and source-branch pins are checked again at publication.
Multiple reviewed merges can extend a draft with a fresh preview each time.
Each may stage only from the last reviewed candidate. Existing `graph.merge`
keeps its established semantics for other clients.

Operator-selected tool allowlists define reviewer independence. An authoring
session can be allowed to preview and omit `graph.merge_reviewed` and legacy
`graph.merge`. The independent reviewer uses a separate integration session on
the pinned target, checks the diff and calls `graph.merge_reviewed`. A review
digest matches content and policy, and carries no authorization of its own.
Successful staging does not publish. Coordination tools and claim owners
are local to a trusted store. A client's declared owner is scheduling data,
and neither the token nor the store authenticates an external principal.

SQLite store schema 8 adds the `graph_claims` and `graph_claim_requests`
tables in a single migration. Scheduling data stays outside snapshot,
compiler, cache, package and archive identities. For rollback use a backup
from before migration, or export the graph and import it into a schema 7
store with the corresponding binary. Rollback loses active coordination and
retained request receipts. Reassign work after opening the restored store.
