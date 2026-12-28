"""Compare stable generated cases and native observations across platforms and transports."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli, mcp, example = sys.argv[1:]
sys.path.insert(0, str(Path(example).parent))
from agent import Client

payload = Path(example).read_text()
fn, prop, fuzz = [entry["args"]["id"] for entry in json.loads(payload)["changes"]]
with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "samples.sqlite"
    def run(op, *options, data=""):
        return json.loads(subprocess.run([cli, op, db, *options], input=data, text=True,
                                         stdout=subprocess.PIPE, check=True, timeout=30).stdout)

    cold = run("apply", "--jobs", "4", data=payload)
    assert cold["stats"]["test_executions"] == 2 and 1 <= cold["stats"]["jit_links"] <= 2
    assert cold["stats"]["test_worker_processes"] == 2
    assert cold["stats"]["test_cases"] == 320 and cold["stats"]["compilation_executions"] == 1
    warm = run("verify", "--verbose")
    assert warm["ok"] and warm["stats"]["query_executions"] == 0
    assert warm["stats"]["test_cases"] == 0
    assert warm["results"] == run("verify", "--no-cache", "--verbose")["results"]
    assert all(r["status"] == "passed" for r in warm["results"])
    details = warm["results"][0]["details"]
    assert details["inputs"] == "72f4ad232bff9695598dd91ace21d4fbfda3c0eb289b6bc33976b8ea07222d11"
    assert details["outputs"] == "43f664648e4275c5f4c5d8595b5aa511dbc7df0a856ef8a340ccb47eb8ee062a"
    with Client(mcp, db) as client:
        call = client.call
        tx = call("begin")["tx"]
        bad = call("add_test", tx=tx, subject=fn, suite="property", cases=10,
                   seed=1, predicate=["arg", 1], error=True)
        assert bad["error"] == "type"
        assert call("search", tx=tx, kind="test")["total"] == 2
        call("add_test", tx=tx, subject=fn, suite="fuzz", seed=1, cases=257, error=True)
        call("add_test", tx=tx, subject=fn, suite="fuzz", seed=1, cases=10)
        before = call("verify", tx=tx)["stats"]
        assert before["test_cases"] == 10 and before["compilation_executions"] == 0
        call("mutate", tx=tx, id=fn, body=["rem", ["arg", 0], ["arg", 1]])
        failed = call("commit", tx=tx, error=True)
        assert not failed["ok"] and "committed" not in failed
        first = call("counterexamples", id=fuzz, tx=tx)["items"][0]
        bad = first["details"]["counterexample"]
        assert bad == {"reason": "division", "args": [1, 0], "case": 1}
        assert call("execute", tx=tx, id=fn, args=bad["args"], error=True)["error"] == "division"
        failed_batch = call("execute", tx=tx, id=fn, inputs=[[3, 2], [4, 2], bad["args"]], error=True)
        assert failed_batch["error"] == "division" and failed_batch["case"] == 2
        assert call("execute", id=fn, args=[3, 2], inputs=[[3, 2]], error=True)["error"] == "arguments"
        assert call("execute", id=fn, error=True)["error"] == "arguments"
        for invalid in ([], [[0, 0]] * 257, [[1, 1], [True, 1]], [[0, 0], 4]):
            assert call("execute", id=fn, inputs=invalid, error=True)["error"] in ("type", "limit")
        results = call("execute", id=fn, inputs=[[3, 2], [-3, 2], bad["args"]])
        assert results["results"] == [1, -1, 0] and results["stats"]["jit_links"] == 1
        assert call("execute", id=fn, args=bad["args"])["result"] == 0
        assert call("remove", tx=tx, id=prop, error=True)["error"] == "protected"
        call("abort", tx=tx)
    assert run("verify")["stats"]["query_executions"] == 0
