"""Structured authoring must elaborate into ordinary checked, replayable graphs."""

import argparse
import tempfile
from pathlib import Path

from service import Client, run

a, b, c, d = (["arg", i] for i in range(4))
value = ["ref", "value"]
result = {"ok": "i64", "error": "bool"}
status = {"enum": ["pending", "done", "failed"]}
single = {"enum": ["only"]}
wide = {"enum": [f"label{i}" for i in range(64)]}
external = "demo.clock"
capabilities = {external: {"params": [], "result": "i64"}}


def create(name, params, returns, body, **fields):
    payload = {"interface": {"params": params, "result": returns}, "body": body, **fields}
    return {
        "op": "graph.create",
        "args": {"kind": "function", "id": "$" + name, "name": name, "payload": payload},
    }


def trace(s, x):
    return ["let", ["emit_text", s], x]


def edited(call):
    info = call("describe", topic="flow")
    assert info["format"] == "graphc.flow/1"
    ok = ["ok", "bool", value]
    failure = ["error", "i64", True]
    start = trace("B", a)
    commit = trace("C", b)
    rollback = ["emit_text", "R"]
    transaction = [
        "block",
        ["defer", ["emit_text", "Q"]],
        ["using", "handle", trace("A", 65), ["let", ["emit", ["ref", "handle"]], c], failure],
        ["transaction", start, commit, rollback, ["if", ["is_ok", d], failure, d]],
        ["defer", ["emit_text", "D"]],
        ["try", "value", trace("T", d)],
        ["return_if", ["eq", value, -1], failure],
        ["return", trace("E", ok)],
    ]
    nested = [
        "block",
        ["bind", "seed", a],
        [
            "return",
            [
                "let",
                9,
                [
                    "block",
                    ["bind", "capture", ["local", 0]],
                    [
                        "return",
                        ["fold", 5, 2, ["ref", "seed"], ["add", ["ref", "capture"], ["local", 0]]],
                    ],
                ],
            ],
        ],
    ]
    window = ["block", ["return", ["length", ["input_view"]]]]
    echo = [
        "block",
        ["bind", "buf", ["alloc", "bytes", 1]],
        ["defer", ["emit_text", "D"]],
        [
            "do",
            [
                "mut",
                ["ref", "buf"],
                [
                    "block",
                    ["bind", "letter", ["block", ["bind", "n", a], ["return", ["ref", "n"]]]],
                    ["return", ["push", ["local", 0], ["ref", "letter"]]],
                ],
            ],
        ],
        ["return", ["ref", "buf"]],
    ]
    changes = [
        create("transaction", ["bool"] * 3 + [result], result, transaction),
        create(
            "transaction_status", ["bool", "bool", "i64"], "i64",
            ["block", ["transaction", True, a, trace("R", b), -2,
                       ["eq", ["outcome"], 0], -3], ["return", c]],
        ),
        create(
            "transaction_owner", ["bool", "bool"], "bytes",
            ["block", ["transaction", True, a, b, ["bytes_literal", "commit"],
                       True, ["bytes_literal", "rollback"]],
             ["return", ["bytes_literal", "success"]]],
        ),
        create("nested", ["i64"], "i64", nested),
        create("echo", ["i64"], "bytes", echo),
        create(
            "scope",
            ["bool", "bool"],
            "bytes",
            [
                "block",
                [
                    "transaction",
                    a,
                    b,
                    ["emit_text", "R"],
                    ["alloc", "bytes", 0],
                    ["eq", ["length", ["outcome"]], 0],
                ],
                ["return", ["alloc", "bytes", 2]],
            ],
        ),
        create(
            "recover",
            [result],
            result,
            [
                "block",
                ["transaction", True, True, ["emit_text", "R"], ["if", ["is_ok", a], failure, a]],
                ["try", "value", a],
                ["return", ok],
            ],
        ),
        create(
            "choice",
            [status],
            "i64",
            ["match", trace("M", a), status, {"pending": 1, "done": 2, "failed": 3}],
        ),
        create(
            "one",
            [single],
            "i64",
            ["block", ["bind", "value", 7], ["return", ["match", a, single, {"only": value}]]],
        ),
        create(
            "wide",
            [wide],
            "i64",
            ["match", a, wide, {label: i for i, label in enumerate(wide["enum"])}],
        ),
        create("propagate", [result], result, info["payload"]["body"]),
        create(
            "map",
            [result],
            "i64",
            ["block", ["try", "value", a, ["if", value, 17, 19]], ["return", value]],
        ),
        create(
            "switch",
            [result],
            "i64",
            ["match", a, "value", {"ok": value, "error": ["if", value, 1, 2]}],
        ),
        create(
            "first",
            ["i64"],
            "i64",
            ["block", ["require", ["gt", a, 0], -1], ["return", ["call", "$second", a]]],
        ),
        create(
            "second",
            ["i64"],
            "i64",
            ["if", ["lt", a, 2], ["call", "$first", 0], trace("X", ["call", "$window"])],
            effects="infer",
        ),
        create("window", [], "i64", window),
        create("wrapper", [], "i64", ["block", ["return", ["call", "$leaf"]]]),
        create(
            "leaf", [], "i64", ["external", external], effects="infer", capabilities=capabilities
        ),
        create(
            "owned",
            ["bool"],
            "bytes",
            [
                "block",
                ["using", "x", 1, a, ["alloc", "bytes", 0]],
                ["return", ["alloc", "bytes", 4]],
            ],
        ),
        {"op": "graph.add_test", "args": {"subject": "$nested", "args": [5], "expected": 23}},
    ]
    tx = call("begin")["tx"]
    preview = call("preview", tx=tx, changes=changes)
    ids = preview["refs"]
    inferred = preview["inferred"]
    for entry in ("first", "second"):
        assert inferred[ids[entry]]["effects"] == ["input", "memory", "output"]
    assert inferred[ids["window"]]["effects"] == ["input", "memory"]
    assert inferred[ids["nested"]]["effects"] == []
    assert inferred[ids["wrapper"]]["capabilities"] == capabilities
    assert call("stage_review", tx=tx, review=preview["review"])["snapshot"] == preview["snapshot"]
    committed = call("commit", tx=tx)
    assert committed["ok"] and committed["stats"]["test_executions"] == 1, committed
    stored = call("query", id=ids["nested"], fields=["payload"])["payload"]
    assert stored["body"][0] == "let" and stored["effects"] == []
    # Renaming a source binding alone does not invalidate the graph.
    renamed = [
        "block",
        ["bind", "base", a],
        [
            "return",
            [
                "let",
                9,
                [
                    "block",
                    ["bind", "capture", ["local", 0]],
                    [
                        "return",
                        ["fold", 5, 2, ["ref", "base"], ["add", ["ref", "capture"], ["local", 0]]],
                    ],
                ],
            ],
        ],
    ]
    edit = call(
        "preview", changes=[{"op": "graph.mutate", "args": {"id": ids["nested"], "body": renamed}}]
    )
    assert edit["snapshot"] == edit["before"]
    return ids


def execute(call, ids):
    def check(name, args, expected, trace=None, **options):
        run = call("execute", id=ids[name], args=args, **options)
        assert run["result"] == expected and (trace is None or run["output"]["data"] == trace), (
            name,
            run,
        )

    yes, no, failure = {"ok": 17}, {"error": False}, {"error": True}
    check("transaction", [True, True, True, yes], yes, "ABTEDCAQ")
    check("transaction", [False, True, True, yes], failure, "ABAQ")
    check("transaction", [False, True, True, no], no, "ABAQ")
    check("transaction", [True, False, True, yes], failure, "ABTEDCRAQ")
    check("transaction", [True, True, False, yes], failure, "ABTEDCAQ")
    check("transaction", [True, True, True, no], no, "ABTDRAQ")
    check("transaction", [True, True, True, {"ok": -1}], failure, "ABTDRAQ")
    check("transaction_status", [True, False, 0], 0, "")
    check("transaction_status", [False, True, 0], -2, "R")
    check("transaction_status", [False, False, 0], -3, "R")
    check("transaction_status", [True, True, 17], 17, "R")
    check("transaction_status", [True, False, 17], -3, "R")
    for start, rolled_back, value in [(True, False, b"success"), (False, True, b"commit"),
                                       (False, False, b"rollback")]:
        check("transaction_owner", [start, rolled_back], {"hex": value.hex()})
    check("recover", [no], no, "R")
    check("recover", [yes], yes)
    check("scope", [True, False], {"hex": ""}, "R")
    check("scope", [True, True], {"hex": ""})
    check("scope", [False, False], {"hex": ""})
    check("nested", [2], 20)
    check("echo", [97], {"hex": "61"}, "D")
    for flag in (True, False):
        check("owned", [flag], {"hex": ""})
    check("propagate", [yes], {"ok": 18})
    check("propagate", [no], no)
    check("map", [yes], 17)
    check("map", [no], 19)
    check("switch", [no], 2)
    check("switch", [yes], 17)
    check("one", ["only"], 7)
    for i, label in enumerate(status["enum"]):
        check("choice", [label], i + 1, "M")
    for i in (0, 1, 31, 32, 63):
        check("wide", [wide["enum"][i]], i)
    check("first", [4], 3, "X", input="abc")
    check("first", [1], -1, input="abc")
    assert call("execute", id=ids["wrapper"], args=[], error=True)["error"] == "capability_denied"


def invalid(call):
    def reject(expected, body, **opts):
        error = call(
            "preview",
            changes=[
                create("invalid", opts.pop("params", []), opts.pop("result", "i64"), body, **opts)
            ],
            error=True,
        )
        assert error["error"] == expected, error

    for body in [
        ["block"],
        ["block", ["return", 1], ["return", 2]],
        ["block", ["bind", "value", 1], ["bind", "value", 2], ["return", value]],
        ["block", ["do", 1], ["return", ["local", 0]]],
        ["block", ["return", ["outcome"]]],
        ["block", ["return", value]],
        ["block", ["using", "bad name", 1, 2], ["return", 1]],
        ["block", ["try", "value", 1], ["return", 1]],
        ["match", a, "x", {"ok": 1}],
        ["match", a, status, {"pending": 1, "failed": 3}],
        ["match", a, status, {"pending": 1, "done": 2, "typo": 4}],
        ["match", a, status, {"pending": 1, "done": 2, "failed": 3, "extra": 4}],
    ]:
        reject("flow", body)
    reject("type", ["match", 1, single, {"only": 1}])
    reject("type", ["block", ["using", "v", 0, 2, 3], ["return", 1]])
    reject(
        "type",
        ["block", ["try", "value", a], ["return", ["ok", "i64", 1]]],
        params=[result],
        result={"ok": "i64", "error": "i64"},
    )
    reject("effects", ["block", ["return", ["emit_text", "hello"]]], effects=[])
    reject("capability", ["block", ["return", ["external", external]]])
    reject("limit", ["block", *([["do", 0]] * 50), ["return", 0]])
    reject(
        "moved",
        [
            "block",
            ["bind", "value", ["alloc", "bytes", 1]],
            ["do", ["drop", value]],
            ["return", ["length", value]],
        ],
    )
    conflict = [
        create(
            "combine", [], "i64", ["block", ["do", ["call", "$one"]], ["return", ["call", "$two"]]]
        ),
        create("one", [], "i64", ["external", external], effects=[], capabilities=capabilities),
        create(
            "two",
            [],
            "i64",
            ["external", external, True],
            effects=[],
            capabilities={external: {"params": ["bool"], "result": "i64"}},
        ),
    ]
    error = call("preview", changes=conflict, error=True)
    assert error["error"] == "capability" and "conflicting" in error["message"], error


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    tools = parser.parse_args().bin
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "flow.sqlite"
        with Client(tools / "graph-mcp", db, "--structured-only", "--timeout-ms", "30000") as agent:
            ids = edited(agent.call)
            execute(agent.call, ids)
            invalid(agent.call)
        run(work, tools / "graphc", "verify", db)
        warm = run(work, tools / "graphc", "verify", db)
        fresh = run(work, tools / "graphc", "verify", db, "--no-cache")
        assert warm["ok"] and fresh["ok"] and warm["snapshot"] == fresh["snapshot"]
        assert warm["stats"]["test_executions"] == 0 and fresh["stats"]["test_executions"] == 1, (
            warm,
            fresh,
        )


if __name__ == "__main__":
    main()
