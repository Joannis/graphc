#!/usr/bin/env python3
"""Exercise the six acceptance demonstrations against real GraphC processes."""

import argparse
import json
from pathlib import Path
import tempfile

from agent import Client, ARG, RESULT, contract, function, demo


def changed(stats, query, labels):
    return sorted(labels[node] for node in stats["queries"][query]["nodes"])


def objects(compilation, labels):
    assert len(compilation["items"]) == compilation["total"]
    return {labels[unit["id"]]: unit["object"] for unit in compilation["items"]}


def cached_objects(call, labels, **view):
    build = call("compile", **view)
    assert build["stats"]["query_executions"] == 0
    return objects(build, labels)


def unchanged(call, labels, expected):
    compiled = call("compile")
    assert objects(compiled, labels) == expected
    verified = call("verify")
    assert verified["ok"] and verified["snapshot"] == compiled["snapshot"]
    build, check = compiled["stats"], verified["stats"]
    totals = {key: build[key] + check[key] for key in build}
    for key in ("query_executions", "compilation_executions", "test_executions",
                "verification_executions", "solver_checks", "jit_links"):
        assert totals[key] == 0, (key, totals)
    totals["compile_validations"] = build["cache_validations"]
    totals["verify_validations"] = check["cache_validations"]
    return totals


def navigation(binary, database):
    labels, ids, tests = {}, {}, {}
    with Client(binary, database, "--policy", "tested") as client:
        call = client.call
        tx = call("begin")["tx"]

        def add(name, body, expected):
            subject = call("create", tx=tx, kind="function", name=name,
                           payload=function(body))["id"]
            ids[name] = subject
            test = call("add_test", tx=tx, subject=subject, args=[3], expected=expected)["id"]
            labels[subject] = labels[test] = name
            tests[name] = test
            return ["call", subject, ARG]

        distance = add("Distance", ["add", ARG, 1], 4)
        motor = add("Motor", ["mul", ARG, 2], 6)
        nav = add("Navigation", ["add", distance, motor], 10)
        serialization = add("Serialization", ["sub", ARG, 1], 2)
        telemetry = add("Telemetry", serialization, 2)
        add("Application", ["add", nav, telemetry], 12)
        compiled = call("compile", tx=tx)
        cold = call("verify", tx=tx)["stats"]
        assert compiled["stats"]["compilation_executions"] == cold["test_executions"] == 6
        assert cold["compilation_executions"] == 0
        original = objects(compiled, labels)
        assert set(original) == set(ids)
        call("commit", tx=tx)
        warm = unchanged(call, labels, original)
        print("A  Unchanged build")
        print(f"Compilation executions:  {warm['compilation_executions']}")
        print(f"Test executions:         {warm['test_executions']}")
        print(f"Verification executions: {warm['verification_executions']}")
        print(f"Cache validations:       {warm['cache_validations']} "
              f"({warm['compile_validations']} compile, {warm['verify_validations']} verify)")
        print(f"JIT links:               {warm['jit_links']}")

    with Client(binary, database, "--policy", "tested") as client:
        call = client.call
        restarted = unchanged(call, labels, original)
        print("E  New process", json.dumps(restarted, sort_keys=True))
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["Distance"], body=["if", ["eq", ARG, 3], 4, ARG])
        affected = call("verify", tx=tx, verbose=True)["stats"]
        compiled = changed(affected, "compile", labels)
        checked = changed(affected, "run_test", labels)
        assert compiled == ["Distance"]
        assert checked == ["Application", "Distance", "Navigation"]
        after = cached_objects(call, labels, tx=tx)
        assert {k for k in original if after[k] != original[k]} == {"Distance"}
        print("B  Distance edit", {"compiled": compiled, "tested": checked})
        print("   Fully cached", sorted(set(ids) - set(checked)))
        call("commit", tx=tx)

    # The test edit deliberately uses a separate, specification-authorized session.
    with Client(binary, database, "--allow-spec-changes") as client:
        call = client.call
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=tests["Motor"],
             payload={"subject": ids["Motor"], "args": [7], "expected": 14})
        edited = call("verify", tx=tx, verbose=True)["stats"]
        assert edited["compilation_executions"] == 0
        assert changed(edited, "run_test", labels) == ["Motor"]
        assert cached_objects(call, labels, tx=tx) == after
        print("D  Test edit", {"compiled": changed(edited, "compile", labels),
                                "tested": changed(edited, "run_test", labels)})
        call("commit", tx=tx)


def boundary(binary, database):
    with Client(binary, database, "--policy", "critical") as client:
        call = client.call
        tx = call("begin")["tx"]
        inc = call("create", tx=tx, kind="function", name="increment",
                   payload=function(["add", ARG, 1]))["id"]
        spec = call("create", tx=tx, kind="contract",
                    payload=contract(inc, ["eq", RESULT, ["add", ARG, 1]]))["id"]
        caller = call("create", tx=tx, kind="function", name="twice",
                      payload=function(["add", ["call", inc, ARG], 1]))["id"]
        use = call("create", tx=tx, kind="contract",
                   payload=contract(caller, ["eq", RESULT, ["add", ARG, 2]], [spec]))["id"]
        proof = call("create", tx=tx, kind="proof", payload={"contract": use})["id"]
        a = call("add_test", tx=tx, subject=inc, args=[40], expected=41)["id"]
        b = call("add_test", tx=tx, subject=caller, args=[40], expected=42)["id"]
        labels = {inc: "increment", caller: "twice", spec: "increment", use: "twice",
                  a: "increment", b: "twice", proof: "twice"}
        call("commit", tx=tx)
        original = cached_objects(call, labels)
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=inc, body=["sub", ARG, -1])
        stats = call("verify", tx=tx, verbose=True)["stats"]
        assert changed(stats, "compile", labels) == ["increment"]
        assert changed(stats, "run_test", labels) == ["increment", "twice"]
        assert changed(stats, "verify_contract", labels) == ["increment"]
        assert stats["queries"]["verify_proof"]["reused"] == 1
        assert cached_objects(call, labels, tx=tx)["twice"] == original["twice"]
        print("C  Preserved contract", {
            "compiled": changed(stats, "compile", labels),
            "tested": changed(stats, "run_test", labels),
            "proved": changed(stats, "verify_contract", labels),
            "proof_reused": "twice"})
        call("commit", tx=tx)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    binary = parser.parse_args().bin / "graph-mcp"
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        navigation(binary, root / "navigation.sqlite")
        boundary(binary, root / "contract.sqlite")
        print("F  Agent workflow", json.dumps(demo(binary, root / "agent.sqlite")))
