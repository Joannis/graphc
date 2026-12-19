"""Check task call frames, channel plans, cancellation and scoped invalidation."""
import argparse
import json
from pathlib import Path
import tempfile

from flow import a, b
from service import Client, run
from specializations import stage


def samples():
    def function(name, params, result, **fields):
        payload = {"interface":{"params":params, "result":result}, "effects":[], **fields}
        return {"op":"graph.create","args":{"kind":"function","id":"$"+name,"payload":payload}}

    def channel(name):
        return ["channel", name]

    def sender(name, *args, **kw):
        return {"channel": name, "call": "$" + name, "args": list(args), **kw}

    outcome = {"ok": "i64", "error": "i64"}
    pair = {"record": {"flag":"bool", "x":"i64"}}

    def group(name, params, result, jobs, finish, *sources):
        return function(name, params, result, tasks={
            "format": "graphc.tasks/1", "workers": 2, "deadline_ms": 4000,
            "spawn": jobs, "join": {"call": "$" + finish, "args": list(sources)}})

    return [
        function("scale", ["i64"], "i64", body=["mul", a, 3]),
        function("offset", ["i64"], "i64", body=["add", a, 2]),
        function("sub", ["i64", "i64"], "i64", body=["sub", a, b]),
        function("select", [pair], "i64", body=["if", ["field", a, "flag"],
                 ["field", a, "x"], 0]),
        function("pair", ["i64"], pair, body=["record", {"flag": ["gt", a, 0], "x":a}]),
        function("check", ["i64"], outcome, body=["if", ["lt", a, 0],
                 ["error", "i64", a], ["ok", "i64", a]]),
        function("divide", ["i64", "i64"], outcome,
                 body=["ok", "i64", ["div", a, b]]),
        group("fork", ["i64"], "i64", [sender("scale", a), sender("offset", a)],
              "sub", channel("scale"), channel("offset")),
        group("twice", ["i64", "i64"], "i64", [sender("scale", b),
              {"channel": "other", "call": "$scale", "args":[channel("scale")]}],
              "sub", a, channel("other")),
        group("compound", ["i64"], "i64", [sender("pair", a)], "select", channel("pair")),
        group("cancel", ["i64", "i64"], outcome,
              [sender("check", a, cancel_on_error=True), sender("offset", b)],
              "divide", channel("check"), channel("offset"))
    ]

def main(tools, root):
    db = root / "tasks.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--solver-ms", "12000"]
    mode = {"stage": "backend"}
    targets = run(root, tools / "graphc", "version")["targets"]
    groups = {"fork": 3, "twice": 2, "compound": 2, "cancel": 3}
    with Client(mcp, db, *flags) as agent:
        ids = stage(agent.call, samples())
    for optimization in [[], ["-O2"]]:
        with Client(mcp, db, *flags, *optimization) as agent:
            for triple in targets:
                for key, count in groups.items():
                    node = ids[key]
                    proof = agent.call("validate_translation", id=node, triple=triple, request=mode)
                    assert proof["status"] == "proven" and proof["machine_code_checked"], (key, proof)
                    assert not proof["scheduler_checked"] and len(proof["checks"]) == 2
                    assert len(proof["wrappers"]) == proof["checked_wrappers"] == count
                    assert len(proof["modules"]) == count + 1
                    assert len({w["id"] for w in proof["wrappers"]}) == count
                    assert not proof["stats"].get("jit_links", 0)

    with Client(mcp, db, *flags, "--allow-spec-changes") as agent:
        call = agent.call
        node = ids["fork"]
        first = call("validate_translation", id=node, request=mode)
        assert not first["stats"]["query_executions"]
        assert call("validate_translation", id=node,
                    request=dict(mode, requires=["gt", a, 0]))["status"] == "unsupported"
        assert call("validate_translation", id=ids["twice"],
                    request=dict(mode, candidate=ids["sub"]))["status"] == "unsupported"
        # Schedule-only edits preserve every independently checked entry.
        payload = call("query", id=node, fields=["payload"])["payload"]
        payload["tasks"]["workers"] = 1
        tx = call("begin")["tx"]
        call("mutate", id=node, tx=tx, payload=payload)
        serial = call("validate_translation", id=node, tx=tx, request=mode)
        assert serial["status"] == "proven" and serial["artifact"] != first["artifact"], serial
        assert serial["task_group"]["workers"] == 1
        assert serial["task_group"]["schedule"] != first["task_group"]["schedule"]
        assert serial["modules"] == first["modules"] and serial["wrappers"] == first["wrappers"]
        assert not serial["stats"]["solver_checks"] and not serial["stats"]["compilation_executions"]
        call("commit", tx=tx)
        tx = call("begin")["tx"]
        call("mutate", id=ids["scale"], tx=tx, body=["mul", a, 4])
        update = call("validate_translation", id=node, request=mode, tx=tx)
        assert update["status"] == "proven" and update["artifact"] != serial["artifact"]
        assert update["stats"]["compilation_executions"] == 1 and update["stats"]["solver_checks"]
        assert update["task_group"] == serial["task_group"]
        before = {w["id"]: w["evidence"] for w in serial["wrappers"]}
        after = {w["id"]: w["evidence"] for w in update["wrappers"]}
        assert before.keys() == after.keys()
        assert {k for k in before if before[k] != after[k]} == {ids["scale"]}
        call("commit", tx=tx)
        warm = call("validate_translation", id=node, request=mode)
        assert not warm["stats"]["query_executions"] and not warm["stats"]["solver_checks"]
        assert warm["artifact"] == update["artifact"]
    with Client(mcp, db, *flags, "--no-cache") as agent:
        fresh = agent.call("validate_translation", id=node, request=mode)
        assert fresh["artifact"] == warm["artifact"]
        assert fresh["stats"]["solver_checks"] and not fresh["stats"]["query_reused"]

    rules = [{"op": "graph.validate_translation", "id": ids[name], "request": mode}
             for name in groups]
    policy = root / "policy.json"
    policy.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": rules}))
    with Client(mcp, db, *flags, "--policy-file", policy) as agent:
        call = agent.call
        verified = call("verify", verbose=True)
        assert len(verified["results"]) == len(rules)
        assert all(r["machine_code_checked"] and not r["scheduler_checked"]
                   for r in verified["results"])
        plans = {r["subject"]: r["task_group"] for r in verified["results"]}

        def execute(key, *args):
            reply = call("execute", id=ids[key], args=list(args))
            assert reply["tasks"] == plans[ids[key]]
            return reply["result"]

        assert execute("fork", 8) == 22
        assert execute("twice", 16, 2) == -16
        assert execute("compound", -4) == 0
        assert execute("compound", 9) == 9
        assert execute("cancel", 10, 3) == {"ok": 2}
        assert execute("cancel", -8, -2) == {"error": -8}
        failure = call("execute", id=ids["cancel"], args=[1, -2], error=True)
        assert "division" in str(failure), failure


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
