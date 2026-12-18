"""Lexical and runtime functions share the ordinary graph execution and proof paths."""
import argparse
import tempfile
from pathlib import Path

from flow import create, trace
from service import Client, run

a, b = ["arg", 0], ["arg", 1]
x, total = ["ref", "x"], ["ref", "total"]
v = {"vector": "i64", "capacity": 6}
bits = {"vector": "bool", "capacity": 6}
fn = {"variant": {"add": {"delta": "i64"}, "negative": {}, "scale": {"times": "i64"}}}
choices = {"add": ["$add", "delta"], "negative": ["$neg"], "scale": ["$mul", "times"]}
runtime = ["callback", a, choices]
positive = ["lambda", ["x"], ["gt", x, 0]]
neg = {"negative": {}}
plus = {"add": {"delta": 4}}
mult = {"scale": {"times": -3}}


def main(tools, root):
    db = root / "functions.sqlite"
    cli = tools / "graphc"
    with Client(tools / "graph-mcp", db, "--allow-spec-changes") as client:
        call = client.call
        sample = call("describe", topic="callbacks")["payload"]
        arr = sample["interface"]["result"]
        call_body = ["apply", ["lambda", ["x"], ["apply", ["partial", "$add", x], 4]], b]
        nested = ["block", ["bind", "base", b],
                  ["return", ["let", 5, ["reduce", ["lambda", ["total", "x"],
                              ["add", ["add", total, x], ["add", ["local", 0], ["ref", "base"]]]],
                              a, 0]]]]
        choose = ["if", a, ["variant", fn, "negative", {}],
                  ["variant", fn, "add", {"delta": b}]]
        callback = ["callback", trace("A", ["call", "$choice", a, b]), choices]
        double = ["lambda", ["x"], ["mul", 2, x]]
        changes = [
            create("sample", [arr, "i64"], arr, sample["body"]),
            create("transform", [fn, v], v, ["map", runtime, b]),
            create("evaluate", [fn, "i64"], "i64", ["apply", runtime, b]),
            create("choice", ["bool", "i64"], fn, choose, effects=[]),
            create("viaReturn", ["bool", "i64"], "i64", ["apply", callback, trace("B", 8)]),
            create("add", ["i64"] * 2, "i64", ["add", a, b], effects=[]),
            create("neg", ["i64"], "i64", ["sub", 0, a], effects=[]),
            create("mul", ["i64"] * 2, "i64", ["mul", a, b], effects=[]),
            create("emit", ["i64"], "i64", trace("T", a), effects=["output"]),
            create("filter", [v], v, ["filter", positive, a]),
            create("flags", [v], bits, ["map_into", positive, a, ["vector", "bool", 6]]),
            create("sum", [v], "i64", ["reduce", "$add", ["map", double, a], 0]),
            create("range", ["i64"], "i64", ["reduce_each", "$add", ["range", 0, a], 0]),
            create("nested", [v, "i64"], "i64", nested),
            create("strict", [], "i64", ["apply", ["lambda", ["x", "y"], ["add", x, x]],
                                           trace("X", 21), trace("Y", 7)]),
            create("capture", [v], v, ["map", ["partial", "$add", trace("A", 2)], trace("B", a)]),
            create("call", ["i64"] * 2, "i64", call_body),
            create("effect", [fn, v], v, ["map", ["callback", a, {**choices, "negative": ["$emit"]}], b]),
            {"op": "graph.add_test", "args": {"subject": "$transform", "args": [plus, [1, 2]],
                                             "expected": [5, 6]}},
            {"op": "graph.create", "args": {"kind": "contract", "payload": {
                "subject": "$evaluate", "contract": {"requires": ["is_case", a, "negative"],
                "ensures": ["eq", ["result"], ["sub", 0, b]], "assumptions": ["$addC", "$negC", "$mulC"]}}}},
        ]
        for subject, expr in (("add", ["add", a, b]), ("mul", ["mul", a, b]),
                              ("neg", ["sub", 0, a])):
            changes.append({"op": "graph.create", "args": {"kind": "contract", "id": "$" + subject + "C", "payload": {
                "subject": "$" + subject, "contract": {"requires": True,
                "ensures": ["eq", ["result"], expr], "assumptions": []}}}})
        tx = call("begin")["tx"]
        plan = call("preview", tx=tx, changes=changes)
        ids = plan["refs"]
        call("stage_review", tx=tx, review=plan["review"])
        stats = call("commit", tx=tx)["stats"]
        assert stats["solver_checks"] and stats["test_cases"] == 1
        data = [-1, 0, 3, 5]
        for name, args, expected, output in (
            ("sample", [[2, -1, 4], 3], [5, 2, 7], ""),
            ("transform", [mult, data], [3, 0, -9, -15], ""),
            ("transform", [neg, data], [1, 0, -3, -5], ""),
            ("viaReturn", [False, 34], 42, "AB"),
            ("viaReturn", [True, 34], -8, "AB"),
            ("filter", [data], [3, 5], ""),
            ("flags", [data], [False, False, True, True], ""),
            ("sum", [data], 14, ""),
            ("range", [100], 4950, ""),
            ("nested", [data, 2], 35, ""),
            ("strict", [], 42, "XY"),
            ("capture", [[]], [], "AB"),
            ("capture", [data], [1, 2, 5, 7], "AB"),
            ("effect", [neg, data], data, "TTTT"),
            ("effect", [mult, []], [], ""),
            ("call", [7, 38], 42, ""),
        ):
            r = call("execute", id=ids[name], args=args)
            assert r["result"] == expected and r.get("output", {}).get("data", "") == output, (name, r)
        dispatch = {k: [ids[f[0][1:]], *f[1:]] for k, f in choices.items()}
        for form in (
            ["callback", a, {"negative": [ids["neg"]]}],
            ["callback", a, {**dispatch, "negative": [ids["emit"]]}],
            ["callback", a, {**dispatch, "add": [ids["add"], "wrong"]}],
            ["callback", a, {**dispatch, "add": [ids["neg"], "delta"]}],
            ["callback", a, {**dispatch, "negative": []}],
            ["partial", ids["neg"], 1],
            ["lambda", ["x", "x"], x],
            ["lambda", ["x"], ["ref", "missing"]],
            ["lambda", ["x"], True],
            ["partial"], ["callback"], False, [],
        ):
            call("preview", changes=[create("bad", [fn, "i64"], "i64", ["apply", form, b], effects=[])],
                 error=True)
        # Replacing a possible callee invalidates the dependent test.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["add"], body=["sub", a, b])
        failure = call("commit", tx=tx, error=True)
        assert failure["stats"]["test_cases"] == 1, failure
        call("abort", tx=tx)

    warm = run(root, cli, "verify", db, "--verbose")
    fresh = run(root, cli, "verify", db, "--verbose", "--no-cache")
    assert warm["results"] == fresh["results"]
    assert {r["status"] for r in fresh["results"]} == {"passed", "proven"}
    assert warm["stats"]["query_executions"] == fresh["stats"]["query_reused"] == 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
