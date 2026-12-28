# RFC 0166 — Editable promises with verification and fleet dispatch

Status: pilot for bounded Boolean decisions.

A promise belongs in version control. The owner edits the required behavior in
one file and commits it. The implementation and the GraphC checker consume
that file independently. The [promise tool](../../examples/promise.py) can
check an edit in the working tree or send a committed, failing revision to
Qwen Fleet for repair.

## What goes in the record

The [recording access example](../../examples/promises/recording-access.json)
illustrates `graphc.promise/2`. Its sample decision is separate from the
deployed Bridge application.

| Field | Meaning |
| --- | --- |
| `format`, `id` | Format version and stable promise name. Keep the ID when revising the same promise. |
| `claim`, `owner` | The human-readable promise and the person or team accountable for reviewing changes. |
| `scope`, `assumptions` | The boundary covered by the decision and the facts the caller or deployment must establish. |
| `inputs` | One to eight distinct Boolean names in GraphC parameter order. |
| `allow_when` | A list of rows. A row matches when every named input has the stated Boolean value. Omitted inputs can take either value. The result is true if any row matches and false otherwise. An empty list denies all inputs. |
| `examples` | In version 2, up to 32 named situations. Each has a Boolean decision in `allow` and input conditions in `when`. Omitted inputs can take either value. |
| `subject` | Stable UUID of the GraphC function to verify. |
| `implementation` | Repository-relative GraphC expression file ending in `.body.json`. This is the file Fleet can edit in the Git-backed pilot. |

Review the prose, assumptions, and rows together. The checker turns the rows
into an exact postcondition on the result. It checks every input combination,
including positive cases when a row allows access. For example, an
implementation that always denies access fails any promise with an allowed
combination. A check proves the decision over those input values. Validating
identity, reading authoritative membership, enforcing the result at all data
paths, and revoking outstanding links require separate evidence.

Version 2 looks for a concrete situation where two examples expect opposite
decisions, or where an example disagrees with the rule. A contradiction blocks
policy export and Fleet submission. The checker uses the written conditions.
Prose claims and assumptions still require human review. Version 1 records
continue to load. Adding examples in Studio upgrades the saved record to
version 2.

## Edit and check

From the GraphC checkout, with a matching GraphC build:

```sh
export GRAPH_MCP="$PWD/build/dev/graph-mcp"
promise=examples/promises/recording-access.json
python3 examples/promise.py check "$promise"
```

To require a current grant, change the claim to mention it and add
`"grant_current": true` to the row in `allow_when`. Check again. The old
implementation returns true for an expired grant. The report names the
inputs and includes the actual and expected decisions. A proof returns exit
code 0, an unsuccessful analysis returns 1, and an invalid record or tool
failure returns 2.

The same record can check a function already in a local GraphC database.
Supply `--db DB --snapshot N` to select the function at an exact revision.
With `--db DB` alone the tool resolves the current main revision before
checking. For a launcher policy, run
`python3 examples/promise.py policy "$promise"` and have the operator add the
generated analysis rule to the existing
[`graphc.policy/2`](0102-analysis-policy.md). The generated rule covers the
Boolean result. The record's scope and deployment assumptions remain part of
the owner's review. The standalone `check` also verifies the Boolean interface
and absence of effects and host calls.

## Dispatch a repair

Commit the revised promise, then run:

```sh
python3 examples/promise.py dispatch "$promise" \
  --fleet-checkout /path/to/qwen-worker-app
```

Dispatch checks a detached copy of the exact committed revision. If the
implementation already satisfies the promise, the tool returns the proof.
A concrete counterexample creates one bounded task through the existing
Fleet client. The seed contains committed Git history reachable from that
revision. Fleet pins the starting commit and restricts edits to the body
file. The author and an independent reviewer both run the same proof command
on their candidate. Repeating dispatch for the same commit, file, and promise
uses the same goal and request IDs.

The receipt identifies the promise digest, starting commit, goal, and task.
Use Fleet's existing status and reviewed fetch commands to inspect the result.
When the promise changes while a job is running, the next dispatch gets its
own goal. Before applying an older reviewed result, check the candidate
against the current promise. Release signoff remains with the operator.

This pilot dispatches Git-backed expression edits. Checking a shared GraphC
snapshot is supported through a local copy. Updating a shared Fleet GraphC
program requires a typed MCP assignment and a broker-side proof gate.

## Studio and assistant access

The [Studio promise editor](../../studio/README.md#edit-promises-in-studio)
provides a form, named examples, a contradiction report, and a conversation
panel. AI additions to assumptions carry a visible marker in the form and
the prefix `AI assumption: ` in the saved description. The proof does not
treat assumption text as an established fact.

In the opt-in Fleet mode, applying a reviewed update saves the promise and
queues the repair in a background thread. Studio creates a Git revision in
a disposable checkout, with only the approved promise changed relative to
the checked baseline. It verifies the committed body and checker before
submission. The user's current branch and staging area are outside that
operation. The Fleet receipt pins the revision and the body is the worker's
only editable file. The browser shows the receiving queue's task state
while the Studio process is running.

The stdio MCP offers `promise.read`, `promise.check`, and `promise.propose`.
Proposals are tied to the exact saved revision. A model can prepare and check
a proposal, and the browser presents it for the user to apply. The Studio
launcher selects which file the MCP can edit through that interface.

## Trust and compatibility

The trusted specification is the reviewed Git revision. A record's owner
field is descriptive. GraphC returns evidence separately with the promise
digest, subject revision, proof statement, closure and analysis status.
Fleet's check is tied to the candidate tree. Only the operator's Fleet
connection can dispatch work. Use a protected revision for the promise,
checker, and Fleet routing.

The format is a versioned authoring document. GraphC's existing store,
compiler, policy loader, and execution worker use their current formats.
Future temporal or deployment checks can add their own typed acceptance
criteria when their input models and enforcement paths are available.
