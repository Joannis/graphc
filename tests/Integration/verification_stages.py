"""Exercise revision-pinned progressive verification using ordinary MCP stdio."""

import json
import os
from pathlib import Path
import select
import shutil
import subprocess
import sys
import tempfile

EXAMPLES = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(EXAMPLES))
sys.path.insert(0, str(EXAMPLES.parent / "benchmarks"))
from agent import Client
from mcp_tasks_wire import params, task_id, terminal, tool
from throughput import PipelinedClient, call, pipe, tool_params


def seed(cli, db):
    graph = json.loads((EXAMPLES / "release.json").read_text())
    result = subprocess.run(
        [cli, "apply", db, "--no-cache", "--no-mutation-testing"],
        input=json.dumps(graph), text=True, capture_output=True, timeout=60, check=True,
    )
    return [change["args"]["id"] for change in graph["changes"]], json.loads(result.stdout)


def run(mcp, cli, db):
    (subject, _, unit, integration, *_), committed = seed(cli, db)
    revision = committed["snapshot"]
    snapshot = committed["committed"]
    pinned = {"snapshot": snapshot, "revision": revision}
    base_flags = ("--structured-only", "--no-mutation-testing")
    with Client(mcp, db, *base_flags) as client:
        schema = next(tool["inputSchema"] for tool in client.rpc("tools/list", {})["tools"]
                      if tool["name"] == "graph.verify_stage")
        assert set(schema["required"]) == {"stage", "revision"}, schema
        assert schema["properties"]["run"]["type"] == "boolean", schema
        call = client.call
        assert call("verify_stage", stage="release", **pinned)["status"] == "pending"
        assert call("verify_stage", stage="release", **pinned).get("observation") is None
        assert call("verify_stage", stage="invalid", **pinned, error=True)["error"] == "field"
        assert call("verify_stage", stage="affected", **pinned, error=True)["error"] == "field"
        assert call("verify_stage", stage="integration", revision=revision,
                    error=True)["error"] == "view"
        shape = call("verify_stage", stage="structural", id=subject, run=True, **pinned)
        assert shape["status"] == "executed" and shape["stats"]["test_executions"] == 0, shape
        affected = {"stage": "affected", "id": subject, "run": True, "verbose": True}
        cold = call("verify_stage", **affected, **pinned)
        assert cold["status"] == "executed", cold
        assert cold["stats"]["test_executions"] == cold["stats"]["jit_links"] == 2, cold
        assert {item["obligation"] for item in cold["items"]} == {unit, integration}, cold
        warm = call("verify_stage", **affected, **pinned)
        assert warm["status"] == "reused", warm
        assert warm["stats"]["test_executions"] == 0 and warm["stats"]["test_reused"] == 2, warm
        assert cold["items"] == warm["items"], warm
        assert cold["observation"] == warm["observation"], warm
        assert call("verify_stage", stage="integration", run=True, **pinned)["report"]["ok"]
        review = call("verify_stage", stage="release", run=True, **pinned)
        assert review["report"]["ok"] and review["report"]["reproducible_artifacts"] == 2, review
        assert review["status"] == "executed" and review["observation"], review
        adversarial = call("verify_stage", stage="adversarial", id=subject, run=True, **pinned)
        assert adversarial["snapshot"] == revision and adversarial["report"]["counts"], adversarial
        tx = call("begin")["tx"]
        edit = call("batch", tx=tx, changes=[{"op": "graph.mutate", "args": {
            "id": subject, "body": ["add", ["arg", 0], 2]}}])
        current = edit["snapshot"]
        assert current != revision, edit
        stale = call("verify_stage", stage="integration", tx=tx, revision=revision, run=True)
        assert stale["status"] == "stale" and "observation" not in stale, stale
        assert call("verify_stage", stage="release", tx=tx, revision=current,
                    run=True, error=True)["error"] == "view"
        rejected = call("verify_stage", stage="affected", tx=tx, revision=current,
                        id=subject, run=True)
        assert rejected["status"] == "failed" and "observation" not in rejected, rejected
        assert call("commit", tx=tx, error=True)["ok"] is False
        assert call("search", kind="function", limit=1)["snapshot"] == revision
        call("abort", tx=tx)

    with Client(mcp, db, *base_flags, "--policy", "tested") as tested:
        stronger = tested.call("verify_stage", stage="release", run=True, **pinned)
        assert stronger["status"] == "failed" and "observation" not in stronger, stronger
        assert any(row["error"] == "missing_test" for row in stronger["report"]["diagnostics"])

    with Client(mcp, db, *base_flags, "--allow-spec-changes") as editor:
        call = editor.call
        call("branch", snapshot=snapshot, name="without-release-suite")
        draft = call("begin", branch="without-release-suite")["tx"]
        call("remove", tx=draft, id=integration)
        newer = call("commit", tx=draft)
        request = {"stage": "release", "snapshot": newer["committed"], "run": True}
        old = call("verify_stage", revision=revision, **request)
        assert old["status"] == "stale" and "observation" not in old, old
        denied = call("verify_stage", revision=newer["snapshot"], **request)
        assert denied["status"] == "failed" and "observation" not in denied, denied
        assert any(row["error"] == "missing_integration" for row in denied["report"]["diagnostics"])

    fresh_flags = (*base_flags, "--no-cache")
    with Client(mcp, db, *fresh_flags) as fresh:
        control = fresh.call("verify_stage", **affected, **pinned)
        assert control["items"] == cold["items"]
        assert control["stats"]["test_executions"] == 2 and control["stats"]["test_reused"] == 0


def worker_recovery(mcp, cli, work):
    db = work / "recovery.sqlite"
    (subject, *_), committed = seed(cli, db)
    binary = work / "graph-mcp"
    shutil.copy2(mcp, binary)
    mode = work / "mode"
    mode.write_text("block")
    worker = work / "graph-runner"
    real = str(cli.with_name("graph-runner"))
    worker.write_text(f"""#!{sys.executable}
import os
from pathlib import Path
import sys
mode = Path({str(mode)!r}).read_text()
if mode == 'crash':
    sys.exit(71)
if mode == 'block':
    Path({str(work / 'pid')!r}).write_text(str(os.getpid()))
    Path({str(work / 'ready')!r}).write_bytes(b'R')
    with open({str(work / 'release')!r}, 'rb') as stream:
        stream.read(1)
os.execv({real!r}, [{real!r}, *sys.argv[1:]])
""")
    worker.chmod(0o700)
    command = [binary, "--db", db, "--structured-only", "--no-mutation-testing"]
    args = {"stage": "affected", "id": subject, "run": True,
            "snapshot": committed["committed"], "revision": committed["snapshot"]}
    with (pipe(work / "ready") as ready, pipe(work / "release"),
          PipelinedClient(command, timeout=15) as client):
        def wait_for_worker():
            assert select.select([ready], [], [], 5)[0] and os.read(ready, 1) == b"R"
            return int((work / "pid").read_text())

        def reaped(pid):
            # An unpinned request follows the cancelled verification on the same lane.
            observed = call(client, "search", kind="function", limit=1)
            assert observed["snapshot"] == committed["snapshot"]
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                return
            raise AssertionError("cancelled verification leaked its worker")

        blocked = client.request("tools/call", tool_params("verify_stage", **args))
        pid = wait_for_worker()
        client.notify("notifications/cancelled", {"requestId": blocked})
        reaped(pid)

        task = task_id(tool(client, "verify_stage", **args))
        pid = wait_for_worker()
        client.rpc("tasks/cancel", params({"taskId": task}))
        assert terminal(client, task)["status"] == "cancelled"
        reaped(pid)

        mode.write_text("crash")
        failed = call(client, "verify_stage", **args)
        assert failed["status"] == "failed" and "observation" not in failed, failed
        assert failed["stats"]["test_reused"] == 0, failed
        mode.write_text("run")
        recovered = call(client, "verify_stage", **args)
        assert recovered["status"] == "executed", recovered
        assert recovered["stats"]["test_executions"] == 2, recovered

    with PipelinedClient(command, timeout=15) as restarted:
        resumed = call(restarted, "verify_stage", **args)
        assert resumed["status"] == "reused", resumed
        assert resumed["stats"]["test_executions"] == 0 and resumed["stats"]["test_reused"] == 2


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="graphc-verification-stages-") as directory:
        mcp, cli = (Path(arg).resolve() for arg in sys.argv[1:])
        run(mcp, cli, Path(directory) / "graph.sqlite")
        worker_recovery(mcp, cli, Path(directory))
