"""Structured operands have the same scope, effects and identity as wrapped bodies."""
import argparse
from pathlib import Path
import tempfile

from flow import a, b, create, trace
from service import Client


def main(tools, root):
    db = root / "operands.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    values = {"array": "i64", "length": 3}
    tag = {"variant": {"add": {"delta": "i64"}, "negate": {}}}
    delta = ["payload", "operation", "delta"]
    local = ["local", 0]
    # The source local still refers to the outer let from inside both hidden
    # match bindings and the lambda introduced for each mapped element.
    transform = ["let", b, ["at", ["match", a, {"variant": "operation"}, {
        "add": ["map", ["lambda", ["item"], ["add", ["ref", "item"], delta]], local],
        "negate": ["map", "$negate", local],
    }], 1]]
    conditional = ["if", a, ["apply", "$loud", b], ["block", ["return", b]]]
    record = {"record": {"map": "i64", "match": "i64"}}
    fields = ["record", {"map": ["apply", "$negate", a], "match": b}]
    pair = ["call", "$negate", ["apply", ["partial", "$plus", 4], a]]
    index = ["local", 1]
    loop = ["fold", 3, 3, 0, ["add", local, ["apply",
            ["lambda", ["x"], ["mul", ["ref", "x"], index]], ["at", a, index]]]]
    outcome = ["add", 10, ["block", ["return_if", a, 1], ["return", 2]]]
    labels = ["apply", "map", "match", "block"]
    symbols = {"array": {"enum": labels}, "length": len(labels)}
    cases = [
        ("direct", [{"add": {"delta": 5}}, [1, 37, 3]], 42, ""),
        ("direct", [{"negate": {}}, [1, 37, 3]], -37, ""),
        ("branch", [True, 4], 4, "A"),
        ("branch", [False, 3], 3, ""),
        ("pair", [2, 4], {"map": -2, "match": 4}, ""),
        ("argument", [38], -42, ""),
        ("weighted", [[99, 2, 20]], 42, ""),
        ("exit", [True], 11, ""), ("exit", [False], 12, ""),
        ("opaque", [], labels, ""),
    ]

    def evaluate(call, **options):
        for key, args, expected, output in cases:
            got = call("execute", id=ids[key], args=args, **options)
            assert got["result"] == expected and got.get("output", {}).get("data", "") == output, got

    with Client(mcp, db, *flags) as agent:
        call = agent.call
        tx = call("begin")["tx"]
        plan = call("preview", tx=tx, changes=[
            create("direct", [tag, values], "i64", transform),
            create("wrapped", [tag, values], "i64", ["block", ["return", transform]]),
            create("branch", ["bool", "i64"], "i64", conditional),
            create("pair", ["i64", "i64"], record, fields),
            create("argument", ["i64"], "i64", pair),
            create("weighted", [values], "i64", loop),
            create("exit", ["bool"], "i64", outcome),
            create("opaque", [], symbols, ["literal", symbols, labels], effects=[]),
            create("loud", ["i64"], "i64", trace("A", a), effects=["output"]),
            create("negate", ["i64"], "i64", ["sub", 0, a], effects=[]),
            create("plus", ["i64"] * 2, "i64", ["add", a, b], effects=[]),
        ])
        ids = plan["refs"]
        call("stage_review", tx=tx, review=plan["review"])
        call("commit", tx=tx)

        def payload(name):
            return call("query", id=ids[name], fields=["payload"])["payload"]

        assert payload("branch")["effects"] == ["output"]
        assert payload("direct") == payload("wrapped")
        assert payload("opaque")["body"] == ["literal", symbols, labels]
        evaluate(call)
        # Editing the target hidden in a partial affects its caller and
        # leaves an unrelated cached lowering usable.
        tx = call("begin")["tx"]
        call("mutate", id=ids["plus"], body=["sub", a, b], tx=tx)
        assert call("execute", tx=tx, id=ids["argument"], args=[38])["result"] == 34
        unchanged = call("execute", tx=tx, id=ids["direct"], args=cases[0][1])
        assert unchanged["result"] == 42 and not unchanged["stats"]["query_executions"]
        call("abort", tx=tx)
        tx = call("begin")["tx"]
        inner = ["apply", ids["negate"], b]
        call("mutate", tx=tx, id=ids["branch"], body=["if", a, inner, b])
        assert call("execute", tx=tx, id=ids["branch"], args=[True, 5])["result"] == -5
        call("abort", tx=tx)
        for bad in (["add", 1, ["apply", ["lambda", ["x"], local], 2]],
                    ["if", True, 0, ["match", a, {"variant": "case"}, {"add": 0}]],
                    ["add", ["apply", ids["loud"], 1], 0]):
            call("preview", changes=[create("bad", [tag], "i64", bad, effects=[])], error=True)
    with Client(mcp, db, "--no-cache") as agent:
        evaluate(agent.call)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
