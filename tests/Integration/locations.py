"""Locate the exact failing expression in ORC, AOT and verification, then repair it."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cli, server, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import ARG, RESULT, Client, contract, function

literal = ["literal", {"array": "i64", "length": 3}, [3, 5, 6]]
bad = ["div", 7, ["local", 0]]
record = ["record", {"flag": True, "reading": ["if", ["lt", ARG, 0], bad, bad]}]
body = ["let", literal, ["fold", 3, 2, 0, ["field", record, "reading"]]]
origin = "/2/4/1/1/reading/"


def location(field, path, op):
    return {"field": field, "path": path, "operation": op}


def check_guards(root, db, *flags):
    with Client(server, db, "--structured-only", *flags) as client:
        call = client.call
        tx = call("begin")["tx"]
        helper = call("create", tx=tx, kind="function", payload=function(body))
        target = helper["id"]
        main = call(
            "create", tx=tx, kind="function", name="main", payload=function(["call", target, ARG])
        )["id"]
        snapshot = call("commit", tx=tx)["committed"]
        binary = root / "program"
        subprocess.run([cli, "build", db, *flags, "--exe", binary], check=True, capture_output=True)
        tx = call("begin")["tx"]
        obligation = call("create", tx=tx, kind="contract", payload=contract(target, True))["id"]
        checks = {}
        for arg, value, branch in [(-1, 1, "2"), (0, 2, "3")]:
            result = call(
                "add_test", tx=tx, subject=main, suite="integration", args=[arg], expected=value
            )
            checks[arg] = result["id"], location("body", origin + branch, "div")
        report = call("verify", tx=tx, error=True)
        assert not report["diagnostics"] and len(report["results"]) == 3
        evidence = {e["obligation"]: e["details"] for e in report["results"]}
        witness = evidence[obligation]["counterexample"]
        assert witness["node"] == target and witness["args"] == [0]
        assert witness["reason"] == "division" and witness["location"] == checks[0][1]
        assert call("counterexamples", tx=tx)["stats"]["query_executions"] == 0
        edits = []
        sites = {}
        for arg, (test, expected) in checks.items():
            orc = call("execute", id=main, args=[arg], error=True)
            assert orc == evidence[test]["diagnostic"]
            assert orc["node"] == target and orc["location"] == expected
            aot = json.loads(native(binary, arg, status=2))
            assert aot == {"error": "division", "node": target, "site": orc["site"]}
            selected = call("expressions", id=target, site=aot["site"], depth=0, verbose=True)
            assert selected["body"] == bad and selected["items"][0]["path"] == expected["path"]
            assert selected["revision"] == helper["revision"]
            sites[arg] = aot["site"]
            edits.append({"path": expected["path"], "body": 1 if arg < 0 else 2})
        assert sites[-1] != sites[0]
        call("mutate", tx=tx, id=target, if_revision=helper["revision"], edits=edits)
        committed = call("commit", tx=tx)
        assert committed["ok"] and committed["stats"]["test_executions"] == 2
        assert call("execute", id=main, inputs=[[-1], [0]])["results"] == [1, 2]
    with Client(server, db, "--structured-only", *flags) as client:
        assert client.call("verify")["stats"]["query_executions"] == 0
        for arg, site in sites.items():
            result = client.call("expressions", id=target, snapshot=snapshot, site=site, depth=0)
            assert result["items"][0]["path"] == checks[arg][1]["path"]
            failed = client.call("execute", id=main, snapshot=snapshot, args=[arg], error=True)
            assert failed["location"] == checks[arg][1]


def predicates(db):
    with Client(server, db) as client:
        call = client.call
        tx = call("begin")["tx"]
        target = call("create", tx=tx, kind="function", payload=function(ARG))["id"]
        # Odd arguments satisfy the claim. Even arguments fail while evaluating it.
        bad_guard = ["eq", ["div", 1, ["bit_and", ARG, 1]], 1]
        pre = call("create", tx=tx, kind="contract", payload=contract(target, True, pre=bad_guard))[
            "id"
        ]
        post = call("create", tx=tx, kind="contract", payload=contract(target, bad_guard))["id"]
        false = call(
            "create", tx=tx, kind="contract", payload=contract(target, ["ne", RESULT, ARG])
        )["id"]
        prop = call(
            "add_test",
            tx=tx,
            subject=target,
            suite="property",
            seed=0,
            cases=5,
            predicate=["and", True, bad_guard],
        )["id"]
        spec = call(
            "create", tx=tx, kind="contract", payload=contract(target, True, pre=["gt", ARG, 0])
        )["id"]
        caller = call(
            "create", tx=tx, kind="function", payload=function(["add", 1, ["call", target, ARG]])
        )["id"]
        requires = call("create", tx=tx, kind="contract", payload=contract(caller, True, [spec]))[
            "id"
        ]
        results = call("counterexamples", tx=tx)["items"]
        errors = {row["obligation"]: row["details"]["counterexample"] for row in results}
        assert errors.keys() == {pre, post, false, prop, requires}
        for node, field in [(pre, "requires"), (post, "ensures")]:
            assert errors[node]["node"] == node
            assert errors[node]["location"] == location("contract." + field, "/1", "div")
        assert errors[false]["location"] == location("contract.ensures", "", "ne")
        assert errors[prop]["location"] == location("predicate", "/2/1", "div")
        assert errors[requires]["abstract"] and errors[requires]["node"] == caller
        assert errors[requires]["location"] == location("body", "/2", "call")
        call("abort", tx=tx)


for options in ([], ["-O2"]):
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        check_guards(root, root / "test.sqlite", *options)
        predicates(root / "contracts.sqlite")
