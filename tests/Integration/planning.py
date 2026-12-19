"""Fill only a failed step, and let the existing resolver judge the entire program."""
import argparse
import tempfile
from pathlib import Path

from hierarchy import operations
from semantic_library import ARG, FLAGS, OUT, Client, request, uid

B = ["arg", 1]
BASE = dict(params=["i64", "i64"], output="i64", effects=[], evidence=["formal_proof"])
PROGRAM = dict(BASE, ensures=["eq", OUT, ["add", ["mul", ARG, B], 1]],
               test=dict(args=[3, 4], expected=13))
MAXIMUM = dict(BASE, test=dict(args=[3, 4], expected=4),
               ensures=["and", ["and", ["ge", OUT, ARG], ["ge", OUT, B]],
                        ["or", ["eq", OUT, ARG], ["eq", OUT, B]]])
DIVISION = dict(BASE, ensures=["eq", OUT, ["div", ARG, B]], test=dict(args=[9, 3], expected=3))
DOMAIN = ["and", ["ne", B, 0], ["or", ["ne", ARG, -(2**63)], ["ne", B, -1]]]


def plan(client, goal, **view):
    return request(client, "plan", goal, **view)


def negative(client):
    call = client.call
    tx = call("begin")["tx"]

    def reject(goal):
        result = plan(client, goal, tx=tx)
        assert result["status"] != "compatible" and result["obligations"], result
        assert not result["changes"] and not result["planning"]["proposed_bodies"]
        return result["obligations"][0]

    assert reject(dict(PROGRAM, construction={"max_generated": 1}))["code"] == "construction_limit"
    assert reject(dict(PROGRAM, construction={"max_generated": 0}))["code"] == "no_compatible_step"
    assert reject(dict(PROGRAM, test=dict(args=[3, 4], expected=14)))["code"] == "planning"
    assert reject(dict(MAXIMUM, construction={"attempts": 1}))["code"] == "unresolved_implementation"
    vague = reject(dict(MAXIMUM, ensures=["ge", OUT, 0]))
    assert vague["code"] == "specification_adequacy" and vague["detail"]["status"] == "ambiguous"
    assert reject(DIVISION)["code"] == "unestablished_composition"
    reject(dict(DIVISION, requires=["ne", B, 0]))  # MIN / -1 still fails.
    marked = plan(client, dict(DIVISION, requires=DOMAIN), tx=tx)
    assert marked["status"] == "compatible" and marked["domain"]["requires"] == DOMAIN
    for extra in (dict(capability="fixed.identity"), dict(target="absent"),
                  dict(constraints={"maximum_latency_ns": 10}),
                  dict(required_effects=["network.connect"]), dict(evidence=["unavailable"])):
        reject(dict(PROGRAM, **extra))
    assert call("stdlib.plan", tx=tx, request=dict(PROGRAM, construction=dict(max_generated=7)),
                error=True)["error"] == "range"
    assert call("stdlib.plan", tx=tx, request=dict(PROGRAM, construction=dict(ignore_limits=True)),
                error=True)["error"] == "field"
    # No generated object from any speculative trial leaked into the view.
    assert not request(client, "find", dict(params=BASE["params"], output="i64"), tx=tx)["total"]
    max_plan = plan(client, MAXIMUM, tx=tx)
    generated, = max_plan["planning"]["generated"]
    assert generated["witnesses"] and generated["search"]["refuted_by_witness"]
    assert generated["search"]["verification_attempts"] >= 2
    both = plan(client, PROGRAM, tx=tx)
    assert both["planning"]["proposed_bodies"] == 2
    assert [r["step"] for r in both["planning"]["rounds"][:-1]] == [0, 1]
    call("abort", tx=tx)


def prepare(client):
    tx = client.call("begin")["tx"]
    operations(client, tx)
    result = plan(client, PROGRAM, tx=tx)
    assert result["status"] == "compatible" and result["strategy"] == "dataflow", result
    assert result["authority"] == "specification" and result["authorized"]
    assert result["planning"]["proposed_bodies"] == 1
    item, = result["planning"]["generated"]
    assert item["ensures"] == ["eq", OUT, ["mul", ARG, B]]
    assert result["steps"][0]["subject"] == item["subject"]
    assert result["steps"][1]["subject"] == uid("add")
    assert result["compatibility_scope"] == "checked_contract" and not result["obligations"]
    assert {e["status"] for e in item["evidence"]} == {"proven", "passed"}
    assert item["adequacy"] and result["resolution"]["manifest"]["request"]["ensures"] == PROGRAM["ensures"]
    return tx, result


def same(a, b):
    for key in ("entry", "candidate", "planning", "evidence", "resolution", "changes"):
        assert a[key] == b[key], key


def run(binary, db):
    with Client(binary, db, *FLAGS) as agent:
        negative(agent)
        tx, known = prepare(agent)
        warm = plan(agent, PROGRAM, tx=tx)
        same(known, warm)
        for group in ("plan_stats", "stats"):
            assert not warm[group]["solver_checks"] and not warm[group]["test_executions"]
        agent.call("abort", tx=tx)
    with Client(binary, db, *FLAGS, "--no-cache") as cold:
        tx, result = prepare(cold)
        same(known, result)
        assert result["stats"]["test_executions"] and result["stats"]["solver_checks"]
        cold.call("batch", tx=tx, changes=result["changes"])
        assert cold.call("commit", tx=tx)["ok"]
    with Client(binary, db, *FLAGS) as agent:
        reused = plan(agent, dict(PROGRAM, construction=dict(max_generated=0)))
        assert reused["status"] == "compatible" and not reused["changes"]
        assert not reused["planning"]["generated"] and reused["entry"] == known["entry"]
        replay = plan(agent, {"resolution": known["resolution"]})
        assert replay["replayed"] and replay["entry"] == known["entry"]
        assert agent.call("execute", id=known["entry"], args=[5, -2])["result"] == -9
        tx = agent.call("begin")["tx"]
        helper = known["planning"]["generated"][0]["subject"]
        agent.call("mutate", id=helper, tx=tx, body=["add", ARG, B])
        err = agent.call("stdlib.plan", request={"resolution": known["resolution"]}, tx=tx, error=True)
        assert err["error"] == "stale_resolution"
        agent.call("abort", tx=tx)
    # A proposal does not grant its own registration authority.
    with Client(binary, db, "--structured-only") as agent:
        proposal = plan(agent, MAXIMUM)
        assert proposal["status"] == "compatible" and not proposal["authorized"]
        assert not plan(agent, PROGRAM)["changes"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        run(parser.parse_args().bin.resolve() / "graph-mcp", Path(work) / "planning.sqlite")
