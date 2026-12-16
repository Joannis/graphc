"""A successful local check cannot hide another function's failed obligation."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli, mcp, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client, ARG, RESULT, contract, function


def no_work(reply):
    for key in ("stats", "previous_stats"):
        if key in reply:
            assert reply[key]["query_executions"] == 0, reply


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "target.sqlite"
    with Client(mcp, db, "--policy", "tested", "--jobs", "4") as client:
        call = client.call
        tx = call("begin")["tx"]
        fn = call("create", tx=tx, kind="function", payload=function(ARG))["id"]
        other = call("create", tx=tx, kind="function", payload=function(3))["id"]
        test = call("add_test", tx=tx, subject=fn, args=[3], expected=3)["id"]
        bad = call("add_test", tx=tx, subject=other, args=[42], expected=42)["id"]
        claim = call("create", tx=tx, kind="contract",
                     payload=contract(fn, ["eq", RESULT, ARG]))["id"]
        proof = call("create", tx=tx, kind="proof", payload={"contract": claim})["id"]
        first = call("evidence", id=fn, tx=tx)
        assert first["total"] == 3 and {item["obligation"] for item in first["items"]} == {claim, proof, test}
        assert all(r["status"] == "not_evaluated" for r in first["items"])
        no_work(first)
        assert call("verify", id=fn, policy="tested", tx=tx, error=True)["error"] == "policy"
        one = call("verify", id=fn, tx=tx)
        assert "policy" not in one and one["target"] == fn and one["obligations"] == 3
        assert one["stats"]["test_executions"] == 1 and one["stats"]["solver_checks"] == 1
        passed = call("evidence", id=fn, tx=tx, limit=1)
        assert passed["next"] == 1 and passed["total"] == 3
        no_work(passed)
        page = call("evidence", id=fn, tx=tx, limit=2, offset=passed["next"])
        assert [x["obligation"] for x in passed["items"] + page["items"]] == sorted([claim, proof, test])
        assert all("details" not in item for item in page["items"])
        assert call("evidence", tx=tx, id=bad)["items"][0]["status"] == "not_evaluated"
        failures = call("counterexamples", id=fn, tx=tx)
        assert failures["total"] == 0 and failures["target"] == fn
        no_work(failures)
        blocked = call("commit", tx=tx, error=True)
        assert blocked["stats"]["test_executions"] == 1 and "committed" not in blocked
        assert call("evidence", tx=tx, id=bad)["items"][0]["status"] == "failed"
        call("mutate", id=other, body=ARG, tx=tx)
        commit = call("commit", tx=tx)["committed"]

        tx = call("begin")["tx"]
        call("mutate", id=fn, tx=tx, body=["add", ARG, 0])
        stale = call("evidence", id=fn, tx=tx)
        no_work(stale)
        assert stale["from"] == commit
        assert all(item["status"] == "stale" and "previous_key" in item for item in stale["items"])
        still_current = call("evidence", id=fn, snapshot=commit)
        assert sorted(item["status"] for item in still_current["items"]) == ["passed", "proven", "proven"]
        rechecked = call("verify", id=claim, tx=tx)
        assert rechecked["stats"]["test_executions"] == 0 and rechecked["stats"]["solver_checks"] == 1
        # The proof observes the unchanged established contract. The empirical test remains stale.
        updated = call("evidence", id=fn, tx=tx, from_=commit, error=True)
        assert updated["error"] == "field"
        updated = call("evidence", id=fn, tx=tx, **{"from": commit})
        no_work(updated)
        assert {item["obligation"]: item["status"] for item in updated["items"]} == {
            claim: "proven", proof: "proven", test: "stale"}
        final = call("commit", tx=tx)
        assert final["stats"]["test_executions"] == 1 and final["stats"]["solver_checks"] == 0
    data = json.dumps({"id": test, "verbose": True})
    record = json.loads(subprocess.run([cli, "call", db, "graph.evidence"], input=data,
                                       text=True, check=True, stdout=subprocess.PIPE).stdout)
    assert record["items"][0]["details"]["actual"] == 3
    no_work(record)
