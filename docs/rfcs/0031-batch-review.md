# RFC 0031 — Preview and pin an edit batch

Use `graph.impact` to explore a node's transitive dependents. Once an
agent has concrete edits, use `graph.preview` to see which bindings,
compilation units and known evidence those edits can affect. Then submit
the reviewed batch with an optimistic precondition.

## Example

From the repository root with the dev preset built, this program checks
an initial batch against a new store before publishing it. Both calls
launch a fresh process. For MCP, see [Demo F](../../examples/agent.py).

```python
from pathlib import Path
import json
import subprocess
import tempfile

command = Path("build/dev/graphc")
batch = json.loads(Path("examples/increment.json").read_text())
with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "app.sqlite"

    def run(op, request):
        result = subprocess.run([command, op, db, "--policy", "critical"],
                                input=json.dumps(request), capture_output=True,
                                text=True, check=True)
        return json.loads(result.stdout)

    preview = run("preview", batch)
    print(preview["impact"])
    assert preview["impact"]["compile_candidates"] == 1
    assert preview["impact"]["possible_weakenings"] == 0
    applied = run("apply", {**batch, "if_base": preview["base"],
                            "if_review": preview["review"]})
    assert applied["ok"] and applied["snapshot"] == preview["snapshot"]
    print(applied["committed"])
```

## Operations

1. Send `changes` to `graph.preview` or `graphc preview DB`. Use the same
   array of 1–256 operations as `graph.batch`. Select a draft with `tx` or
   a head with `branch` (default main). Optional `if_base` checks the
   local commit the draft or branch started from.
2. The server applies all operations to a temporary fork. It runs the
   ordinary staging checks for permissions, references, payloads, edited
   functions and public bindings. Staging can populate the type and module
   caches. `staging_stats` accounts for this work. It never compiles code,
   calls a solver, executes generated code or updates a draft or branch.
   A branch preview does not use a client-visible transaction slot.
3. The response includes the source commit `base`, source semantic digest
   `before`, proposed semantic digest `snapshot`, branch and `review`.
   Inspect the `impact` summary and page through `items` using `limit`
   and `offset`. When an addition omitted its UUID, copy the corresponding
   `generated` entry's `id` to `changes[index].args.id` before requesting
   another page or submitting the edits. The index starts at zero.
   When using [local names](0034-batch-references.md), also pass back
   the complete `refs` object on subsequent requests.
4. In the same session, [stage the latest preview](0035-staging-a-review.md)
   with `graph.stage_review`. Otherwise, send the original operations
   with resolved IDs and `if_review` set to
   the digest. A new preview checks the same precondition. To stage the
   batch, use `graph.batch` in the reviewed draft, or begin a transaction
   on the reviewed branch. For the CLI use `graphc apply DB`. A stale
   digest yields `conflict` and leaves the draft unchanged.
5. The ordinary commit gate still authorizes the complete draft, checks
   publication policy, verifies the resulting program and compares the
   branch head. A commit can reject a previewed batch. Other edits may be
   made in the draft after staging. The review only binds the batch.

## Reading the impact

The summary covers all rows, independently of pagination. `bindings`
counts differences including metadata. `possible_weakenings` counts
conservative specification review flags. There is no logical comparison
of old and new guarantees.

`compile_candidates` uses the same [function change rules](0013-function-index.md)
as separate compilation. It includes new and changed implementations
and direct callers that observe a changed ABI or effects. It also includes
readers of changed [typed constants](0032-typed-constants.md). Candidates
are unique. Removed functions are counted separately. `call_interface`
and `constant_value` identify affected callers and readers even when
their own revision is unchanged.

`objects` counts candidates by trace status for the reported target and
optimization. A matching cache entry can already exist after a revert or
import. For each candidate, `compile` contains its `cache_status` and
the prior and proposed object digests when known. A stale record can
become current if an earlier compiler stage recomputes the same output.

The evidence counts compare matching keys before and after the edit.
They include unchanged obligations where a dependency changed. These
are known observations, including failed ones. A stale child contract
can regain the same public statement, restoring a caller's proof before
any solver work on the caller. With `--no-cache`, `cache_checked` is false,
the evidence counts are omitted and object probes report `disabled`.
No counts predict exact execution costs or guarantee publication.
The cache can change independently of the graph between pages.

## Review digest version 1

Use the GraphC `edit-review` domain and GCV1 encoding of this array.

```text
[1, branch, localBase, before, after, orderedOperations, touchedMetadata]
```

Each operation is the lowercase hex `edit-operation` digest of the GCV1
pair `[op, args]`, with the resolved canonical UUID in `args.id` and no
transaction handle. The last field contains one entry per distinct
edited UUID, sorted by UUID. Each entry is `[id, previous, proposed]`.
For either view use null for a missing binding and otherwise the
lowercase hex `edit-metadata` digest of its GCV1 binding note. This is the
metadata object for an implicit assignment and includes the ID vector for
an [annotated function](0042-expression-identities.md).

When a batch has local names, [RFC 0034](0034-batch-references.md)
binds the resolved name map to this digest.

This digest covers even edits that cancel each other within the batch.
It excludes unrelated draft metadata, pagination, session handles,
target configuration, evidence and policy. It grants no permissions and
does not authenticate a reviewer. Both endpoints enforce the privileges
of their own launcher. See the [integration tests](../../tests/Integration/preview.py)
for branch movement, generated IDs, policy enforcement and reuse.
