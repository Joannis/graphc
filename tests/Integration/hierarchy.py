"""Plan a program larger than one schedule and recheck all selected subprograms."""
import argparse
import copy
import json
import tempfile
from pathlib import Path

from semantic_library import ARG, FLAGS, OUT, Client, claim, create, request, uid

VALUE = {"params": ["i64"], "output": "i64", "effects": []}
SECOND = ["arg", 1]


def operations(client, tx):
    call = client.call
    for op in ("add", "sub"):
        term = [op, ARG, SECOND]
        call("batch", tx=tx, changes=[
            create(op, "function", dict(interface={"params": ["i64", "i64"], "result": "i64"},
                                        effects=[], body=term)),
            claim(op, True, ["eq", OUT, term]),
            create(op + "/test", "test",
                   dict(subject=uid(op), args=[5, 3], expected=8 if op == "add" else 2))])
        plan = request(client, "propose", {
            "subject": uid(op), "description": {"key": "arithmetic." + op, "description": op}},
            tx=tx)
        assert plan["accepted"]
        call("batch", tx=tx, changes=plan["changes"])


def term(op, x, y):
    return ["eq", OUT, [op, x, y]]


def cases(client, tx):
    def compose(req):
        return request(client, "compose", req, tx=tx)

    def rejected(req, code):
        r = compose(req)
        assert r["status"] in ("unknown", "incompatible") and not r["changes"], r
        assert r["obligations"][0]["code"] == code, r["obligations"]

    expr = ARG
    for k in range(1, 11):
        expr = ["add", expr, k]
    large = dict(VALUE, ensures=["eq", OUT, expr], test=dict(args=[2], expected=57), partition=2)
    result = compose(large)
    assert result["strategy"] == "hierarchy" and result["authority"] == "specification"
    assert result["authorized"] and len(result["subplans"]) == 4
    assert result["scheduled_calls"] == 14 and not result["obligations"]
    assert result["resolution"]["manifest"]["format"] == "graphc.resolution/6"
    assert len(result["changes"]) == len({x["args"]["id"] for x in result["changes"]})
    # Subexpressions describe requirements. The only generated bodies
    # are wrappers that bind calls to actual existing implementations.
    funcs = [x["args"]["payload"] for x in result["changes"] if x["args"]["kind"] == "function"]
    assert len(funcs) == 5 and all('"add"' not in json.dumps(f["body"]) for f in funcs)
    again = compose(large)
    assert again["changes"] == result["changes"]
    assert not again["plan_stats"]["solver_checks"] and not again["plan_stats"]["test_executions"]
    assert all(not x["plan_stats"]["solver_checks"] for x in again["subplans"].values())
    inc = dict(VALUE, ensures=term("add", ARG, 1), test={"args": [2], "expected": 3})
    assert compose(dict(inc, partition=1))["strategy"] == "dataflow"
    twice = dict(VALUE, goals={"increment": inc}, steps=[
        {"goal": "increment", "args": [ARG]},
        {"goal": "increment", "args": [["step", 0]]}],
        ensures=term("add", ARG, 2), test={"args": [-1], "expected": 1})
    nested = compose(twice)
    assert nested["status"] == "compatible", nested
    assert len(nested["subplans"]) == 1
    steps = nested["resolution"]["manifest"]["request"]["steps"]
    assert steps[0]["subplan"] == steps[1]["subplan"]
    # Repeated use of the same term also shares one call.
    plus = ["add", ARG, 1]
    dag = compose(dict(large, partition=1, ensures=term("add", plus, plus),
                       test={"args": [2], "expected": 6}))
    assert dag["scheduled_calls"] == 3 and len(dag["subplans"]) == 1
    rejected(dict(large, partition=1, ensures=term("mul", plus, 3)), "unresolved_root")
    rejected(dict(large, test={"args": [2], "expected": 0}), "unresolved_root")
    rejected(dict(large, partition=0), "invalid_hierarchy")
    rejected(dict(large, requires=["lt", ARG, 0]), "invalid_hierarchy")
    rejected(dict(large, effects=["memory.write"]), "invalid_hierarchy")
    rejected(dict(large, ensures=term("add", OUT, 2)), "invalid_hierarchy")
    rejected(dict(twice, ensures=term("add", ARG, 3)), "unresolved_root")
    rejected(dict(twice, goals={"other": inc}), "invalid_hierarchy")
    rejected(dict(twice, goals={"increment": inc, "unused": inc}), "invalid_hierarchy")
    cyclic = copy.deepcopy(twice)
    cyclic["goals"]["increment"]["steps"] = [twice["steps"][0]]
    rejected(cyclic, "invalid_hierarchy")
    wrong = copy.deepcopy(twice)
    wrong["goals"]["increment"]["test"]["expected"] = 0
    rejected(wrong, "unresolved_subgoal")
    return result, large


def run(binary, db):
    with Client(binary, db, *FLAGS) as agent:
        call = agent.call
        tx = call("begin")["tx"]
        operations(agent, tx)
        before = call("stdlib.coverage", tx=tx)["snapshot"]
        result, large = cases(agent, tx)
        assert call("stdlib.coverage", tx=tx)["snapshot"] == before
        call("batch", tx=tx, changes=result["changes"])
        assert call("commit", tx=tx)["ok"]
        root, pin = result["entry"], result["resolution"]
        assert call("execute", id=root, args=[100])["result"] == 155
        again = request(agent, "compose", large)
        assert not again["changes"] and again["resolution"] == pin
        replay = request(agent, "compose", {"resolution": pin})
        assert replay["replayed"] and len(replay["selections"]) == 5
        assert not replay["stats"]["test_executions"] and not replay["stats"]["solver_checks"]
        compiled = call("compile", id=root)["items"]
        tx = call("begin")["tx"]
        call("mutate", id=uid("add"), tx=tx, body=["sub", ARG, SECOND])
        assert call("compile", tx=tx, id=root, error=True)["error"] == "stale_resolution"
        call("abort", tx=tx)
        # Broken dependency edges and mismatched pins fail even before compilation.
        tx = call("begin")["tx"]
        child = next(iter(result["subplans"].values()))
        assert call("remove", tx=tx, id=child["resolution"]["id"], error=True)["error"] == "dangling"
        err = call("mutate", tx=tx, id=child["test"], error=True,
                   payload={"subject": child["entry"], "args": [3], "expected": 0})
        assert err["error"] == "library"
        edited = copy.deepcopy(pin["manifest"])
        edited["request"]["steps"][0]["subplan"]["revision"] = "0" * 64
        err = call("mutate", tx=tx, id=pin["id"], payload=edited, error=True)
        assert err["error"] == "library" and "subplan" in err["message"]
        assert call("compile", tx=tx, id=root)["items"] == compiled
        call("abort", tx=tx)
    with Client(binary, db, *FLAGS, "--no-cache") as cold:
        fresh = request(cold, "compose", {"resolution": pin})
        assert fresh["selections"] == replay["selections"]
        assert fresh["stats"]["test_executions"] and fresh["stats"]["solver_checks"]
        assert cold.call("compile", id=root)["items"] == compiled
        assert cold.call("execute", id=root, args=[-55])["result"] == 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    binary = parser.parse_args().bin.resolve() / "graph-mcp"
    with tempfile.TemporaryDirectory() as work:
        run(binary, Path(work) / "plans.sqlite")
