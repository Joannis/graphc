# RFC 0035 — Stage a review in the same session

Repeating an entire edit batch after inspecting its impact can dominate
the input to the next tool call. A session now remembers the operations
behind its most recent successful [preview](0031-batch-review.md). This
allows the client to submit only a transaction handle and review digest.

## Worked example

The example uses the stdio client in [examples/agent.py](../../examples/agent.py).
It runs in a fresh store and leaves verification and publication as
explicit calls. The client can inspect the complete preview, including
the `refs` needed for later calls, before staging.

```python
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, "examples")
from agent import Client

with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "app.sqlite"
    with Client(Path("build/dev/graph-mcp"), db, "--structured-only") as agent:
        call = agent.call
        changes = call("describe", topic="batch")["changes"]
        plan = call("preview", changes=changes)
        assert plan["impact"]["compile_candidates"] == 1
        assert plan["impact"]["possible_weakenings"] == 0
        tx = call("begin")["tx"]
        staged = call("stage_review", tx=tx, review=plan["review"])
        assert staged["snapshot"] == plan["snapshot"]
        assert call("verify", tx=tx)["ok"]
        fn = plan["refs"]["inc"]
        assert call("execute", tx=tx, id=fn, args=[41])["result"] == 42
        assert call("commit", tx=tx)["stats"]["query_executions"] == 0
```

## Retention and validation

- At most one successful preview is retained per native `Session`,
  `graph-mcp` process or `graphc session` process. A successful preview
  replaces its predecessor. A rejected preview leaves it intact.
  Retained operations include the resolved UUIDs for named and anonymous
  additions, the [name map](0034-batch-references.md) and any test inputs
  present in the request. They live in process memory until replacement,
  successful staging by digest, closure of the source draft or session exit.
- Supply `tx` and `review` to `graph.stage_review`. A preview made inside a
  draft requires that same handle. A branch preview can be staged in a
  matching draft. A missing, superseded or consumed review yields `review`.
- Staging runs the ordinary `graph.batch` checks, including validation of
  the resolved operations, permissions, typed references and review digest
  on a fresh fork of the current draft. This preserves unrelated metadata
  edits. A changed input can cause a validation error or a digest
  `conflict`. Rejected calls leave the draft unchanged. Branch movement
  after opening the draft is still checked at commit.
- The response includes `staged`, `snapshot`, `change_count` and
  `staging_stats`. Read assigned IDs from the preview. Commit requires
  a separate `graph.commit` and runs the normal policy.
- To cross processes, repeat the batch with an explicit `if_review`,
  `refs` and generated IDs as needed. This is also the protocol for
  `graphc preview` followed by `graphc apply`. The review digest format
  stays the same.

For an unreviewed batch or explicit repeat, `summary_only: true` on
`graph.batch` or CLI `apply` replaces per-change rows with `change_count`.
The response still includes any assigned `refs` and anonymous `generated`
IDs indexed by position. This setting changes only the response. It
does not participate in the digest or affect validation.

See [session tests](../../tests/Unit/SessionTest.cpp), [real transport
tests](../../tests/Integration/refs.py) and the [benchmark](../../benchmarks/references.py).
