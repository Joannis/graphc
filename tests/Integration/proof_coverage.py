"""An edit must remove obsolete proofs from the public inventory immediately."""

import argparse
import tempfile
from pathlib import Path

from semantic_library import ARG, FLAGS, OUT, Client, claim, function, request, uid, unit


def run(binary, db):
    with Client(binary, db, *FLAGS) as agent:
        call = agent.call
        fields = next(t["inputSchema"]["properties"] for t in agent.rpc("tools/list", {})["tools"]
                      if t["name"] == "stdlib.coverage")
        assert "params" not in fields and "gap" in fields["request"]["properties"]
        assert call("stdlib.coverage", request={"input": "i64"}, error=True)["error"] == "field"
        assert call("stdlib.coverage", request={"gap": "all"}, error=True)["error"] == "field"
        assert call("stdlib.coverage")["total"] == 0
        tx = call("begin")["tx"]
        for key in ("first", "second"):
            body = ["add", ARG, 1]
            call("batch", tx=tx, changes=[
                function(key, body), claim(key, True, ["eq", OUT, body]), unit(key, 0, 1)])
            plan = request(agent, "propose", {
                "description": {"key": "proposal." + key, "description": "Increment."},
                "subject": uid(key)}, tx=tx)
            assert plan["accepted"]
            call("batch", tx=tx, changes=plan["changes"])
        assert call("commit", tx=tx)["ok"]
        audit = call("stdlib.coverage", verbose=True, limit=1)
        assert audit["next"] == 1 and audit["total"] == 2
        assert audit["counts"]["proven"] == audit["counts"]["tested"] == 2
        assert len(audit["suggested_pins"]) == 2 and audit["stats"]["query_executions"] == 0
        assert audit["items"] != call("stdlib.coverage", offset=1)["items"]
        original = call("stdlib.coverage", id=uid("first"))["items"]
        assert original[0]["passed"] == original[0]["tests"] == 1
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=uid("first"), body=0)
        pending = request(agent, "coverage", {"gap": "proof"}, tx=tx, verbose=True)
        assert pending["counts"]["proven"] == pending["counts"]["tested"] == 1
        assert pending["total"] == 1 and uid("first/contract") not in pending["suggested_pins"]
        assert pending["items"][0]["contracts"][0]["status"] == "not_evaluated"
        assert pending["stats"]["query_executions"] == 0
        refused = request(agent, "coverage", {"root": uid("first"), "verify": True}, tx=tx)
        assert refused["total"] == refused["counts"]["refuted"] == 1
        assert refused["stats"]["solver_checks"] and refused["stats"]["test_executions"] == 0
        assert refused["items"][0]["contracts"][0]["status"] == "disproven"
        old = request(agent, "coverage", {"verify": True, "capability": "proposal.first"})
        assert old["items"] == original and old["stats"]["solver_checks"] == 0
        batch = call("stdlib.coverage", requests=[{"gap": "external"}, {"gap": "index"}])
        assert [x["total"] for x in batch["results"]] == [0, 0]
        call("abort", tx=tx)
    with Client(binary, db, *FLAGS, "--no-cache") as agent:
        fresh = request(agent, "coverage", {"verify": True, "root": uid("first")})
        assert fresh["items"] == original and fresh["stats"]["solver_checks"] > 0
        assert fresh["stats"]["test_executions"] == 0
    with Client(binary, db, *FLAGS) as agent:
        # A diamond of implementation calls should count its shared leaf once.
        diamond = {
            "leaf": ["add", ARG, 1],
            "left": ["call", uid("leaf"), ARG],
            "right": ["call", uid("leaf"), ARG],
            "root": ["add", ["call", uid("left"), ARG], ["call", uid("right"), ARG]],
        }
        # Register valid leaf contracts first. Then stage the call edges and
        # check the reachable inventory on the draft, without publishing it.
        tx = agent.call("begin")["tx"]
        increment = ["add", ARG, 1]
        for key in diamond:
            expected = ["add", increment, increment] if key == "root" else increment
            value = 2 if key == "root" else 1
            agent.call("batch", tx=tx, changes=[
                function(key, expected), claim(key, True, ["eq", OUT, expected]), unit(key, 0, value)])
            plan = request(agent, "propose", {
                "description": {"key": "proposal." + key, "description": "Coverage reachability."},
                "subject": uid(key)}, tx=tx)
            assert plan["accepted"]
            agent.call("batch", tx=tx, changes=plan["changes"])
        assert agent.call("commit", tx=tx)["ok"]
        tx = agent.call("begin")["tx"]
        for key, body in diamond.items():
            if key != "leaf":
                agent.call("mutate", tx=tx, id=uid(key), body=body)
        coverage = request(agent, "coverage", {"root": uid("root"), "verify": True}, tx=tx)
        expected_subjects = {uid(key) for key in diamond}
        assert coverage["total"] == len(expected_subjects)
        assert {item["subject"] for item in coverage["items"]} == expected_subjects
        contracts = [item["id"] for subject in coverage["items"] for item in subject["contracts"]]
        assert len(contracts) == len(diamond)
        assert set(contracts) == {uid(key + "/contract") for key in diamond}
        agent.call("abort", tx=tx)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    binary = parser.parse_args().bin.resolve() / "graph-mcp"
    with tempfile.TemporaryDirectory() as work:
        run(binary, Path(work) / "coverage.sqlite")
