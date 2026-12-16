#!/usr/bin/env python3
"""Use a solver witness to turn a passing but incorrect edit into a regression test."""
import argparse
import json
from pathlib import Path
import tempfile

from agent import Client, contract, function


PAGE = 4096
MAX_BYTES = 2**63 - 1
MAX_PAGES = (MAX_BYTES + PAGE - 1) // PAGE
N, AVAILABLE, RESULT = ["arg", 0], ["arg", 1], ["result"]


def identity(index):
    # Keep both the graph and the rejected obligation comparable across machines.
    return f"52000000-0000-4000-8000-{index:012d}"


def seed(call):
    tx = call("begin")["tx"]
    initial = ["if", ["le", N, 0], 0, ["add", ["div", ["sub", N, 1], PAGE], 1]]
    count = call("create", tx=tx, id=identity(1), kind="function", name="page_count",
                 payload=function(initial))

    # Specify the position in the final page. Multiplying the *rounded* page
    # count by PAGE would itself wrap at the upper end of the input domain.
    start = ["mul", ["sub", RESULT, 1], PAGE]
    exact = ["if", ["le", N, 0], ["eq", RESULT, 0],
             ["and", ["and", ["ge", RESULT, 1], ["le", RESULT, MAX_PAGES]],
              ["and", ["lt", start, N], ["le", ["sub", N, start], PAGE]]]]
    rounding = call("create", tx=tx, id=identity(2), kind="contract", name="rounding",
                    payload=contract(count["id"], exact))["id"]

    # A negative request or a negative budget is invalid. Enough pages for
    # MAX_BYTES can accommodate every nonnegative representable request.
    fits = call("create", tx=tx, id=identity(3), kind="function", name="fits", payload={
        "interface": {"params": ["i64", "i64"], "result": "bool"}, "effects": [],
        "body": ["and", ["ge", N, 0], ["le", ["call", count["id"], N], AVAILABLE]]})["id"]
    capacity = ["and", ["ge", N, 0], ["and", ["ge", AVAILABLE, 0],
                ["or", ["ge", AVAILABLE, MAX_PAGES], ["le", N, ["mul", AVAILABLE, PAGE]]]]]
    budget = call("create", tx=tx, id=identity(4), kind="contract", name="budget",
                  payload=contract(fits, ["eq", RESULT, capacity], [rounding]))["id"]
    call("add_test", tx=tx, id=identity(5), subject=count["id"], args=[8193], expected=3)
    call("add_test", tx=tx, id=identity(6), subject=fits, suite="integration", args=[8193, 2],
         expected=False)
    first = call("verify", tx=tx, verbose=True)
    caller_key = next(e["key"] for e in first["results"] if e["obligation"] == budget)
    call("commit", tx=tx)
    return count, fits, rounding, budget, caller_key


def demonstrate(binary, database):
    with Client(binary, database, "--policy", "critical", "--jobs", "2") as client:
        call = client.call
        count, fits, rounding, budget, caller_key = seed(call)
        subject = count["id"]
        tx = call("begin")["tx"]
        # The addition overflows on the last PAGE - 1 positive i64 values.
        risky = ["if", ["le", N, 0], 0, ["div", ["add", N, PAGE - 1], PAGE]]
        changed = call("mutate", tx=tx, id=subject, if_revision=count["revision"], body=risky)
        rejected = call("verify", tx=tx, verbose=True, error=True)
        results = {e["obligation"]: e for e in rejected["results"]}
        tests = [e for e in results.values() if e["kind"] == "test"]
        assert len(tests) == 2 and all(e["status"] == "passed" for e in tests)
        assert results[rounding]["status"] == "disproven"
        assert results[budget]["status"] == "unsupported"
        failed = call("commit", tx=tx, error=True)
        assert not failed["ok"] and "committed" not in failed

        witness = results[rounding]["details"]["counterexample"]
        assert not witness["abstract"] and witness["reason"] == "postcondition"
        n, = witness["args"]
        expected = (n + PAGE - 1) // PAGE  # Python arithmetic has no i64 overflow.
        actual = call("execute", tx=tx, id=subject, args=[n])["result"]
        assert witness["canonical"] and results[rounding]["reusable"]
        assert n == MAX_BYTES - PAGE + 2
        assert actual == witness["actual"] and actual != expected
        assert call("execute", id=subject, args=[n])["result"] == expected
        regression = call("add_test", tx=tx, id=identity(7), subject=subject, args=[n],
                          expected=expected, name="last partial page")
        replay = call("verify", tx=tx, id=regression["id"], error=True)
        assert replay["results"][0]["details"]["actual"] == actual

        safe = ["if", ["le", N, 0], 0,
                ["add", ["div", N, PAGE], ["if", ["ne", ["rem", N, PAGE], 0], 1, 0]]]
        call("mutate", tx=tx, id=subject, if_revision=changed["revision"], body=safe)
        fixed = call("verify", tx=tx, verbose=True)
        checks = fixed["stats"]["queries"]
        assert checks["verify_contract"]["nodes"] == [rounding]
        assert checks["verify_contract"]["reused"] == 1
        assert checks["compile"]["nodes"] == [subject]
        assert checks["run_test"]["executed"] == 3
        assert next(e["key"] for e in fixed["results"] if e["obligation"] == budget) == caller_key
        committed = call("commit", tx=tx)
        assert committed["stats"]["query_executions"] == 0

    with Client(binary, database, "--policy", "critical") as restarted:
        warm = restarted.call("verify")
        assert warm["ok"] and warm["stats"]["query_executions"] == 0
        requests = [-1, 0, 1, PAGE - 1, PAGE, PAGE + 1, n, MAX_BYTES]
        limits = [-1, 0, 1, 2, MAX_PAGES - 1, MAX_PAGES, MAX_BYTES]
        pairs = [[size, limit] for size in requests for limit in limits]
        values = restarted.call("execute", id=fits, inputs=pairs)
        assert values["results"] == [0 <= size <= limit * PAGE for size, limit in pairs]
        assert values["stats"]["compilation_executions"] == 0

    return {"ordinary_tests_passed": len(tests), "rejected_before_publication": True,
            "counterexample": witness, "correct_page_count": expected,
            "witness_key": results[rounding]["key"], "witness_evidence": results[rounding]["evidence"],
            "snapshot": committed["snapshot"],
            "regression_test": regression["id"], "committed": committed["committed"],
            "caller_proof_reused": True, "boundary_checks": len(pairs),
            "warm_verification": warm["stats"]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--db", type=Path, help="retain the program in a new SQLite file")
    args = parser.parse_args()
    if args.db is not None and (args.db.exists() or args.db.is_symlink()):
        parser.error("--db must be a new file")
    with tempfile.TemporaryDirectory() as work:
        result = demonstrate(args.bin / "graph-mcp", args.db or Path(work) / "capacity.sqlite")
        print(json.dumps(result, indent=2))
