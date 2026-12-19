"""Validate runtime collection scans and large folds through their actual loop edges."""
import argparse
import json
from pathlib import Path
import tempfile

from flow import create
from service import Client, run
from specializations import a, b, stage


def samples():
    s, e, k = (["local", i] for i in range(3))

    def each(name, params, step, seed=0, result="i64"):
        return create(name, params, result, ["each", a, seed, step], effects=["memory"])

    def fold(name, step, seed=0):
        return create(name, ["i64", "i64"], "i64", ["fold", 65536, a, seed, step], effects=[])

    view = {"view": "bytes"}
    pair = {"record": {"k": "i64", "v": "i64"}}
    def rec(x, y):
        return ["record", {"k": x, "v": y}]

    def row(key):
        return ["field", s, key]

    return [
        create("pairs", ["i64", "i64"], pair, ["fold", 65536, a, rec(0, 31),
               rec(["add", row("k"), 1], ["add", row("v"), b])], effects=[]),
        create("freq", [view], pair, ["each", a, rec(0, 31),
               rec(["add", row("k"), e], ["add", row("v"), k])], effects=["memory"]),
        create("seeds", ["i64", "i64"], pair, ["fold", 65536, a,
               rec(["if", ["lt", b, 0], 1, 0], 31),
               rec(["add", row("k"), e], ["add", row("v"), b])], effects=[]),
        create("twos", ["i64", "i64"], pair, ["fold", 65536, a, rec(0, 0),
               rec(["add", row("k"), b], ["add", row("v"), e])], effects=[]),
        create("branch", ["i64", "bool"], "i64",
               ["if", b, ["fold", 65536, a, 17, ["add", s, e]], 1], effects=[]),
        create("plusOne", [view], "i64",
               ["add", ["each", a, 0, ["add", s, e]], 1], effects=["memory"]),
        create("twice", [view], "i64",
               ["let", ["each", a, 0, ["add", s, e]], ["add", s, s]], effects=["memory"]),
        create("twins", ["i64"], pair, ["fold", 65536, a, rec(0, 0),
               rec(["add", row("k"), e], ["sub", row("v"), e])], effects=[]),
        each("escape", [view], ["add", s, ["if", ["eq", e, 60], 4,
             ["if", ["eq", e, 38], 5, 1]]]),
        create("prefix", ["i64", "i64"], "i64", ["let", ["emit_text", "~"],
               ["fold", 7, a, 0, ["add", s, ["if", ["lt", e, b], ["emit_text", "ON"],
                                                 ["emit_text", "OFF"]]]]], effects=["output"]),
        each("tally", [view], ["add", s, 1]),
        each("sum", [view], ["add", s, e]),
        each("owner", ["bytes"], ["add", s, e]),
        each("skip", [view, "i64"], ["if", ["lt", e, b], s, ["add", s, e]]),
        each("match", [view, "i64"], ["or", s, ["eq", e, b]], False, "bool"),
        each("position", [view, "i64"], ["if", ["eq", e, b], k, s], -1),
        each("table", [{"view": {"vector": pair}}], ["add", s, ["field", e, "v"]]),
        each("first", [view], ["assert", ["ne", e, 0], ["add", s, e]]),
        each("count", [view], ["add", s, ["length", a]]),
        fold("plus", ["add", s, b]),
        fold("total", ["add", s, e]),
        fold("collatz", ["if", ["eq", ["bit_and", s, 1], 0], ["lshr", s, 1], ["add", ["mul", s, 3], 1]], b),
        fold("safe", ["assert", ["lt", e, b], ["add", s, 1]]),
        create("range", ["i64", "i64"], "i64", ["each", ["range", a, b], 0, ["add", s, e]], effects=["memory"]),
        create("text", [view], "i64", ["each", a, 0, ["add", s, ["emit", e]]], effects=["memory", "output"]),
        create("map", [view], "bytes", ["let", ["alloc", "bytes", ["length", a]],
            ["each", a, ["move", s], ["let", ["mut", s, ["push", s, ["local", 3]]], ["move", e]]]], effects=["memory"])
    ]


def main(tools, root):
    db = root / "loops.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--solver-ms", "12000"]
    mode = {"stage": "backend"}
    targets = run(root, tools / "graphc", "version")["targets"]
    with Client(mcp, db, *flags) as agent:
        assert agent.call("describe", topic="translation")["induction"]
        ids = stage(agent.call, samples() + [
            create("nested", ["i64"], "i64", ["fold", 1024, a, 0,
                   ["fold", 4096, a, ["local", 0], ["add", ["local", 0], 1]]], effects=[]),
        ])
        pending = agent.call("validate_translation", id=ids.pop("nested"), request=mode)
        assert pending["status"] == "unsupported" and "loop" in pending["reason"]
    for optimization in [[], ["-O2"]]:
        with Client(mcp, db, *flags, *optimization) as agent:
            for triple in targets:
                for key, node in ids.items():
                    q = agent.call("validate_translation", id=node, triple=triple, request=mode)
                    assert q["status"] == "proven", (key, q)
                    assert q["machine_code_checked"] and len(q["checks"]) == 2
                    cut = q["induction"]
                    if key == "sum":
                        assert cut["rotated"] == bool(optimization)
                    assert cut["limit"] == (7 if key == "prefix" else 65536 if cut["kind"] == "fold" else 2**24)
                    assert cut["state_words"] == (2 if key in ("pairs", "freq", "twos", "twins", "seeds") else 1)
                    assert not q["stats"]["jit_links"]

    with Client(mcp, db, *flags) as agent:
        call = agent.call
        first = call("validate_translation", id=ids["plus"], request=mode)
        assert first["reusable"] and not first["stats"]["query_executions"], first
        tx = call("begin")["tx"]
        call("mutate", id=ids["plus"], tx=tx, body=["fold", 65537, a, 0,
             ["add", ["local", 0], b]])
        updated = call("validate_translation", id=ids["plus"], request=mode, tx=tx)
        assert updated["status"] == "proven" and updated["reusable"], updated
        assert updated["artifact"] != first["artifact"]
        assert updated["stats"]["solver_checks"] and updated["induction"]["limit"] == 65537
        call("commit", tx=tx)
        warm = call("validate_translation", id=ids["plus"], request=mode)
        assert updated["artifact"] == warm["artifact"]
        assert not warm["stats"]["solver_checks"] and not warm["stats"]["query_executions"], warm
    with Client(mcp, db, *flags, "--no-cache") as agent:
        fresh = agent.call("validate_translation", id=ids["plus"], request=mode)
        assert fresh["artifact"] == updated["artifact"] and fresh["stats"]["solver_checks"]
        assert not fresh["stats"]["query_reused"]

    rules = [{"op": "graph.validate_translation", "id": ids[name], "request": mode}
             for name in ("plus", "range", "owner", "safe", "map", "text", "pairs", "twice", "branch", "prefix")]
    policy = root / "policy.json"
    policy.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": rules}))
    with Client(mcp, db, *flags, "--policy-file", policy) as agent:
        call = agent.call
        verified = call("verify", verbose=True)
        assert len(verified["results"]) == len(rules)
        assert all(r["induction"] and r["machine_code_checked"] for r in verified["results"])

        def execute(key, *args, **kw):
            return call("execute", id=ids[key], args=list(args), **kw)

        assert execute("prefix", 0, 3)["output"]["data"] == "~"
        assert execute("prefix", 7, 3)["output"]["data"] == "~" + "ON" * 3 + "OFF" * 4
        assert execute("branch", -1, False)["result"] == 1
        assert execute("branch", 200, True)["result"] == 17 + sum(range(200))
        assert execute("twice", {"hex": "01" * 150})["result"] == 300
        assert execute("pairs", 256, 9)["result"] == {"k": 256, "v": 31 + 256 * 9}
        assert execute("plus", 0, 7)["result"] == 0
        assert execute("plus", 65537, 7)["result"] == 65537 * 7
        assert "error" in execute("plus", 65538, 7, error=True)
        assert execute("range", 3, 1003)["result"] == sum(range(3, 1003))
        assert execute("owner", {"hex": "41" * 1000})["result"] == 65000
        assert execute("text", {"hex": "41" * 1000})["output"]["data"] == "A" * 1000
        assert execute("map", {"hex": "41" * 180})["result"] == {"hex": bytes(range(180)).hex()}
        assert execute("safe", 100, 100)["result"] == 100
        assert "error" in execute("safe", 101, 100, error=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
