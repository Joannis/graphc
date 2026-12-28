#!/usr/bin/env python3
"""Exercise genuine equivalent improvements and regressions, retaining timing observations."""

import argparse
import json
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from agent import Client


def run(mcp, work):
    db = work / "graph.sqlite"
    journal = work / "experiments.sqlite"
    policy = work / "policy.json"
    flags = ("--structured-only", "--allow-spec-changes", "--no-mutation-testing")
    slow = ["fold", 64, 64, ["arg", 0], ["sub", ["add", ["local", 0], ["local", 1]], ["local", 1]]]
    fast = ["arg", 0]
    names = ("fold", "identity")
    ids = {}
    with Client(mcp, db, *flags) as client:
        tx = client.call("begin")["tx"]
        interface = {"params": ["i64"], "result": "i64"}
        for name, body in zip(names, (slow, fast)):
            ids[name] = client.call("create", tx=tx, kind="function", name=name, payload={
                "interface": interface, "effects": [], "body": body,
            })["id"]
            client.call("add_test", tx=tx, subject=ids[name], args=[0], expected=0)
        commit = client.call("commit", tx=tx)["committed"]
        environment = client.call("budget", id=ids["fold"], observe=False)["environment"]
        prototype = {"format": "graphc.engineering-budget/1", "mode": "required",
                     "environment": environment, "allowed_effects": [],
                     "workload": {"rows": [[0], [321]], "samples": 3},
                     "limits": {"deterministic": True}}
    policy.write_text(json.dumps({"format": "graphc.policy/3", "require": [],
                                  "budgets": [dict(prototype, id=ids[name]) for name in names]}))
    with Client(mcp, db, *flags, "--policy-file", policy, "--experiments", journal) as client:
        for baseline, candidate in (names, tuple(reversed(names))):
            subject = ids[baseline]
            budget = client.call("budget", id=subject, observe=False)["checks"][0]["rule"]
            result = client.call("experiment", action="start", id=subject, snapshot=commit,
                                 budget_id=budget, candidate=ids[candidate], timeout_ms=10000)
            result = client.call("experiment", action="advance", attempt=result["attempt"])
            assert bool(result["changes"]) == (result["status"] == "proposed"), result
            assert client.call("history")["head"] == commit
            if result["changes"]:
                preview = client.call("preview", changes=result["changes"], if_base=commit)
                assert preview["base"] == commit, preview
                assert client.call("history")["head"] == commit
            print(json.dumps({"baseline": baseline, "candidate": candidate, "experiment": result}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    opts = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        run(opts.bin.resolve() / "graph-mcp", Path(work))


if __name__ == "__main__":
    main()
